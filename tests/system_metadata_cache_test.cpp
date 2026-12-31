#include "../src/core/jdbc_catalog_gauss.hpp"
#include "editor.hpp"
#include "editor_completion.hpp"
#include "editor_completion_popup.hpp"
#include "memory_monitor_dialog.hpp"
#include "metadata_controller.hpp"
#include "quesail/operation_timing.hpp"
#include "query_pane.hpp"
#include "quesail/database.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"

#include <QDateTime>
#include <QFile>
#include <QFontMetricsF>
#include <QImage>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>

namespace {

using namespace quesail::sql::compiler;

class MockDatabase final : public quesail::Database {
public:
    using Handler = std::function<quesail::QueryResult(const QString &)>;
    explicit MockDatabase(QString version, Handler handler)
        : version_(std::move(version)), handler_(std::move(handler)) {}

    quesail::QueryResult execute(const QString &sql, quesail::QueryLimits,
                                 const quesail::Cancellation &) override {
        executedSqls << sql;
        return handler_ ? handler_(sql) : quesail::QueryResult{};
    }
    quesail::QueryResult executeBound(const QString &sql, const QVector<QVariant> &,
                                      quesail::QueryLimits,
                                      const quesail::Cancellation &) override {
        executedSqls << sql;
        return handler_ ? handler_(sql) : quesail::QueryResult{};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version_; }

    QString version_;
    Handler handler_;
    QStringList executedSqls;
};

quesail::MetadataObject makeRelation(const QString &database, const QString &schema, const QString &name,
                                     std::initializer_list<QPair<QString, QString>> columns,
                                     const QString &kind = QStringLiteral("view")) {
    quesail::MetadataObject obj;
    obj.kind = kind;
    obj.database = database;
    obj.schema = schema;
    obj.name = name;
    obj.key = quesail::metadataObjectFingerprint(obj.kind, obj.schema, obj.name);
    int ord = 1;
    for (const auto &col : columns) {
        quesail::MetadataColumn c;
        c.name = col.first;
        c.type = col.second;
        c.ordinal = ord++;
        obj.columns.push_back(std::move(c));
    }
    return obj;
}

std::shared_ptr<quesail::MetadataSnapshot> makeSnapshot(quesail::DatabaseKind driver,
                                                        const QString &database,
                                                        const QString &schema,
                                                        bool caseSensitive = true) {
    auto snap = std::make_shared<quesail::MetadataSnapshot>();
    snap->profileId = QStringLiteral("prof-1");
    snap->identity = QStringLiteral("id-1");
    snap->driver = driver;
    snap->database = database;
    snap->schema = schema;
    snap->searchPath << schema;
    snap->caseSensitive = caseSensitive;
    snap->tablesComplete = true;
    snap->columnsComplete = true;
    snap->routinesComplete = true;
    snap->verified = true;
    snap->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    return snap;
}

bool hasDiagnostic(const std::vector<Diagnostic> &diags, DiagnosticCode code) {
    return std::any_of(diags.begin(), diags.end(),
                       [code](const Diagnostic &d) { return d.code == code; });
}

bool hasCompletion(const CompletionResult &res, std::string_view label) {
    return std::any_of(res.items.begin(), res.items.end(),
                       [&](const CompletionItem &item) { return item.label == label; });
}

bool hasScope(const QVector<quesail::SystemMetadataScope> &scopes,
              const QString &db, const QString &schema) {
    return std::any_of(scopes.cbegin(), scopes.cend(), [&](const auto &s) {
        return s.database.compare(db, Qt::CaseInsensitive) == 0 &&
               s.schema.compare(schema, Qt::CaseInsensitive) == 0;
    });
}

} // namespace

class SystemMetadataCacheTest final : public QObject {
    Q_OBJECT

private slots:
    void snapshotClassificationAndTtl() {
        using K = quesail::DatabaseKind;
        struct Case { K driver; const char *db; const char *schema; bool expectSystem; };
        const Case cases[] = {
            {K::Dameng, "DAMENG", "SYS", true},
            {K::Dameng, "DAMENG", "DM_TEST2", false},
            {K::Oracle, "ORCL", "SYS", true},
            {K::Oracle, "ORCL", "HR", false},
            {K::OceanBaseOracle, "OB", "SYS", true},
            {K::SQLServer, "mydb", "sys", true},
            {K::SQLServer, "mydb", "INFORMATION_SCHEMA", true},
            {K::SQLServer, "master", "dbo", true},
            {K::SQLServer, "mydb", "dbo", false},
            {K::Db2, "SAMPLE", "SYSCAT", true},
            {K::Db2, "SAMPLE", "SYSIBM", true},
            {K::Db2, "SAMPLE", "SYSIBMADM", true},
            {K::Db2, "SAMPLE", "DB2INST1", false},
            {K::MySQL, "information_schema", "", true},
            {K::MySQL, "performance_schema", "", true},
            {K::MySQL, "sys", "", true},
            {K::MySQL, "mysql", "", true},
            {K::MySQL, "appdb", "", false},
            {K::OpenGauss, "appdb", "pg_catalog", true},
            {K::OpenGauss, "appdb", "information_schema", true},
            {K::OpenGauss, "appdb", "public", false},
            {K::CockroachDb, "defaultdb", "crdb_internal", true},
            {K::CockroachDb, "defaultdb", "public", false},
        };
        for (const auto &c : cases) {
            auto snap = makeSnapshot(c.driver, QString::fromLatin1(c.db), QString::fromLatin1(c.schema));
            QCOMPARE(snap->isSystemMetadataSnapshot(), c.expectSystem);
            QCOMPARE(snap->effectiveTtlMs(),
                     c.expectSystem ? quesail::MetadataSnapshot::systemTtlMs
                                    : quesail::MetadataSnapshot::ttlMs);
        }
    }

    void damengCatalogLookupCompletionValidationAndHover() {
        auto primary = makeSnapshot(quesail::DatabaseKind::Dameng, "DAMENG", "DM_TEST2", true);
        primary->objects << makeRelation("DAMENG", "DM_TEST2", "T_EMP",
                                         {{"EMP_ID", "INT"}, {"EMP_NAME", "VARCHAR"}}, "table");
        // Shadow USER_OBJECTS in user schema to verify user schema takes precedence.
        primary->objects << makeRelation("DAMENG", "DM_TEST2", "USER_OBJECTS",
                                         {{"CUSTOM_COL", "INT"}}, "table");

        auto sys = makeSnapshot(quesail::DatabaseKind::Dameng, "DAMENG", "SYS", true);
        sys->objects << makeRelation("DAMENG", "SYS", "V$SESSIONS",
                                     {{"SESS_ID", "BIGINT"}, {"STATE", "VARCHAR"}, {"CLNT_IP", "VARCHAR"}});
        sys->objects << makeRelation("DAMENG", "SYS", "USER_OBJECTS",
                                     {{"OBJECT_NAME", "VARCHAR"}, {"OBJECT_TYPE", "VARCHAR"}});
        sys->objects << makeRelation("DAMENG", "SYS", "DBA_SYS_PRIVS",
                                     {{"GRANTEE", "VARCHAR"}, {"PRIVILEGE", "VARCHAR"}});

        quesail::MetadataCatalog catalog(primary, {sys});
        NameResolutionContext ctx;
        ctx.dialect = Dialect::Oracle;
        ctx.database = "DAMENG";
        ctx.schema = "DM_TEST2";
        LanguageOptions dmOpts;
        dmOpts.extension = SqlExtension::Dameng;
        CompletionOptions dmCompOpts;
        dmCompOpts.language = dmOpts;

        // Unqualified V$SESSIONS & DBA_SYS_PRIVS resolve from SYS snapshot.
        auto vs = catalog.findTable(ctx, {"V$SESSIONS"});
        QVERIFY(vs.has_value());
        QCOMPARE(vs->schema, std::string("SYS"));
        QCOMPARE(vs->columns.size(), std::size_t(3));

        auto qvs = catalog.findTable(ctx, {"SYS", "V$SESSIONS"});
        QVERIFY(qvs.has_value());
        QCOMPARE(qvs->name, std::string("V$SESSIONS"));

        // User schema shadows unqualified USER_OBJECTS.
        auto shadow = catalog.findTable(ctx, {"USER_OBJECTS"});
        QVERIFY(shadow.has_value());
        QCOMPARE(shadow->schema, std::string("DM_TEST2"));
        // Explicit SYS.USER_OBJECTS reads from SYS snapshot.
        auto sysUo = catalog.findTable(ctx, {"SYS", "USER_OBJECTS"});
        QVERIFY(sysUo.has_value());
        QCOMPARE(sysUo->schema, std::string("SYS"));

        // Semantic validation catches misspelled columns on V$SESSIONS.
        const std::string okSql = "SELECT SESS_ID, STATE FROM V$SESSIONS;";
        const auto okRes = checkSqlScript(Dialect::Oracle, okSql, dmOpts, &catalog, ctx);
        QVERIFY(!hasDiagnostic(okRes.diagnostics, DiagnosticCode::UnknownTable));
        QVERIFY(!hasDiagnostic(okRes.diagnostics, DiagnosticCode::UnknownColumn));

        const std::string badSql = "SELECT BAD_COL FROM V$SESSIONS;";
        const auto badRes = checkSqlScript(Dialect::Oracle, badSql, dmOpts, &catalog, ctx);
        QVERIFY(!hasDiagnostic(badRes.diagnostics, DiagnosticCode::UnknownTable));
        QVERIFY(hasDiagnostic(badRes.diagnostics, DiagnosticCode::UnknownColumn));

        // Completion suggests real V$SESSIONS columns.
        const std::string compSql = "SELECT s. FROM V$SESSIONS s";
        const auto compRes = completeSql(Dialect::Oracle, compSql, compSql.find('.') + 1, &catalog, ctx, dmCompOpts);
        QVERIFY(hasCompletion(compRes, "SESS_ID"));
        QVERIFY(hasCompletion(compRes, "CLNT_IP"));

        // Hover resolves both unqualified V$SESSIONS and qualified SYS.DBA_SYS_PRIVS (even lowercase).
        auto hover1 = quesail::MetadataCatalog::exactCachedRelation(*primary, {sys}, {"DM_TEST2"}, "v$sessions", false);
        QVERIFY(hover1.has_value());
        QCOMPARE(hover1->name, QStringLiteral("V$SESSIONS"));
        QCOMPARE(hover1->columns.size(), 3);

        auto hover2 = quesail::MetadataCatalog::exactCachedRelation(*primary, {sys}, {"SYS"}, "DBA_SYS_PRIVS", true);
        QVERIFY(hover2.has_value());
        QCOMPARE(hover2->name, QStringLiteral("DBA_SYS_PRIVS"));
    }

    void crossDatabaseSystemCatalogs() {
        // Oracle HR + SYS
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::Oracle, "ORCL", "HR", true);
            auto sys = makeSnapshot(quesail::DatabaseKind::Oracle, "ORCL", "SYS", true);
            sys->objects << makeRelation("ORCL", "SYS", "V$SESSION", {{"SID", "NUMBER"}, {"USERNAME", "VARCHAR2"}});
            sys->objects << makeRelation("ORCL", "SYS", "ALL_TABLES", {{"OWNER", "VARCHAR2"}, {"TABLE_NAME", "VARCHAR2"}});
            quesail::MetadataCatalog catalog(primary, {sys});
            NameResolutionContext ctx;
            ctx.dialect = Dialect::Oracle;
            ctx.database = "ORCL";
            ctx.schema = "HR";
            QVERIFY(catalog.findTable(ctx, {"V$SESSION"}).has_value());
            QVERIFY(catalog.findTable(ctx, {"ALL_TABLES"}).has_value());
        }
        // SQL Server mydb/dbo + sys + INFORMATION_SCHEMA
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::SQLServer, "mydb", "dbo", false);
            auto sys = makeSnapshot(quesail::DatabaseKind::SQLServer, "mydb", "sys", false);
            sys->objects << makeRelation("mydb", "sys", "dm_exec_sessions", {{"session_id", "smallint"}, {"login_name", "nvarchar"}});
            auto info = makeSnapshot(quesail::DatabaseKind::SQLServer, "mydb", "INFORMATION_SCHEMA", false);
            info->objects << makeRelation("mydb", "INFORMATION_SCHEMA", "TABLES", {{"TABLE_NAME", "sysname"}});
            quesail::MetadataCatalog catalog(primary, {sys, info});
            NameResolutionContext ctx;
            ctx.dialect = Dialect::SQLServer;
            ctx.database = "mydb";
            ctx.schema = "dbo";
            QVERIFY(catalog.findTable(ctx, {"sys", "dm_exec_sessions"}).has_value());
            QVERIFY(catalog.findTable(ctx, {"INFORMATION_SCHEMA", "TABLES"}).has_value());
            const std::string sql = "SELECT * FROM sys.";
            const auto res = completeSql(Dialect::SQLServer, sql, sql.size(), &catalog, ctx, {});
            QVERIFY(hasCompletion(res, "dm_exec_sessions"));
            auto hover = quesail::MetadataCatalog::exactCachedRelation(*primary, {sys, info}, {"sys"}, "dm_exec_sessions", true);
            QVERIFY(hover.has_value());
        }
        // IBM Db2 SAMPLE/DB2INST1 + SYSCAT
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::Db2, "SAMPLE", "DB2INST1", true);
            auto syscat = makeSnapshot(quesail::DatabaseKind::Db2, "SAMPLE", "SYSCAT", true);
            syscat->objects << makeRelation("SAMPLE", "SYSCAT", "TABLES", {{"TABSCHEMA", "VARCHAR"}, {"TABNAME", "VARCHAR"}});
            quesail::MetadataCatalog catalog(primary, {syscat});
            NameResolutionContext ctx;
            ctx.dialect = Dialect::Db2;
            ctx.database = "SAMPLE";
            ctx.schema = "DB2INST1";
            QVERIFY(catalog.findTable(ctx, {"SYSCAT", "TABLES"}).has_value());
            const std::string sql = "SELECT * FROM SYSCAT.";
            const auto res = completeSql(Dialect::Db2, sql, sql.size(), &catalog, ctx, {});
            QVERIFY(hasCompletion(res, "TABLES"));
        }
        // openGauss appdb/public + pg_catalog
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::OpenGauss, "appdb", "public", true);
            auto pgcat = makeSnapshot(quesail::DatabaseKind::OpenGauss, "appdb", "pg_catalog", true);
            pgcat->objects << makeRelation("appdb", "pg_catalog", "pg_class", {{"relname", "name"}, {"relkind", "char"}});
            quesail::MetadataCatalog catalog(primary, {pgcat});
            NameResolutionContext ctx;
            ctx.dialect = Dialect::PostgreSQL;
            ctx.database = "appdb";
            ctx.schema = "public";
            QVERIFY(catalog.findTable(ctx, {"pg_catalog", "pg_class"}).has_value());
        }
        // CockroachDB defaultdb/public + crdb_internal
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::CockroachDb, "defaultdb", "public", true);
            auto crdb = makeSnapshot(quesail::DatabaseKind::CockroachDb, "defaultdb", "crdb_internal", true);
            crdb->objects << makeRelation("defaultdb", "crdb_internal", "tables", {{"name", "string"}});
            quesail::MetadataCatalog catalog(primary, {crdb});
            NameResolutionContext ctx;
            ctx.dialect = Dialect::PostgreSQL;
            ctx.database = "defaultdb";
            ctx.schema = "public";
            QVERIFY(catalog.findTable(ctx, {"crdb_internal", "tables"}).has_value());
        }
        // MySQL appdb + performance_schema
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::MySQL, "appdb", "", false);
            auto pfs = makeSnapshot(quesail::DatabaseKind::MySQL, "performance_schema", "", false);
            pfs->objects << makeRelation("performance_schema", "performance_schema", "threads",
                                         {{"THREAD_ID", "bigint"}, {"NAME", "varchar"}}, "table");
            quesail::MetadataCatalog catalog(primary, {pfs});
            NameResolutionContext ctx;
            ctx.dialect = Dialect::MySQL;
            ctx.database = "appdb";
            QVERIFY(catalog.findTable(ctx, {"performance_schema", "threads"}).has_value());
        }
    }

    void referencedSystemScopesDetection() {
        using K = quesail::DatabaseKind;
        QVERIFY(hasScope(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM V$SESSIONS", K::Dameng, "DAMENG", "DM_TEST2"), {}, "SYS"));
        QVERIFY(hasScope(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM SYS.DBA_USERS", K::Oracle, "ORCL", "HR"), {}, "SYS"));
        QVERIFY(hasScope(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM sys.dm_exec_sessions", K::SQLServer, "mydb", "dbo"), {}, "sys"));
        QVERIFY(hasScope(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM INFORMATION_SCHEMA.TABLES", K::SQLServer, "mydb", "dbo"), {}, "INFORMATION_SCHEMA"));
        QVERIFY(hasScope(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM SYSCAT.TABLES", K::Db2, "SAMPLE", "DB2INST1"), {}, "SYSCAT"));
        QVERIFY(hasScope(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM pg_catalog.pg_class", K::OpenGauss, "appdb", "public"), {}, "pg_catalog"));
        QVERIFY(hasScope(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM crdb_internal.tables", K::CockroachDb, "defaultdb", "public"), {}, "crdb_internal"));
        QVERIFY(hasScope(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM performance_schema.threads", K::MySQL, "appdb", ""), "performance_schema", {}));
        // Ordinary user SQL must not trigger any system scope fetch.
        QVERIFY(MetadataController::referencedSystemScopesForSql(
            "SELECT id, name FROM orders WHERE status = 'OPEN'", K::Dameng, "DAMENG", "DM_TEST2").isEmpty());
        QVERIFY(MetadataController::referencedSystemScopesForSql(
            "SELECT * FROM dbo.users", K::SQLServer, "mydb", "dbo").isEmpty());
    }

    void collectSystemMetadataMocked() {
        auto cancel = std::make_shared<std::atomic_bool>(false);
        // Dameng SYS synthesizes V$SESSIONS from all_tab_columns when absent from all_objects.
        {
            quesail::ConnectionProfile p;
            p.id = "dm1"; p.driver = quesail::DatabaseKind::Dameng; p.database = "DAMENG";
            MockDatabase db("DM8", [](const QString &sql) {
                quesail::QueryResult r;
                if (sql.contains("all_objects")) {
                    r.rows = {{"USER_OBJECTS", "VIEW"}};
                } else if (sql.contains("all_tab_columns")) {
                    r.rows = {
                        {"USER_OBJECTS", 1, "OBJECT_NAME", "VARCHAR"},
                        {"V$SESSIONS", 1, "SESS_ID", "BIGINT"},
                        {"V$SESSIONS", 2, "STATE", "VARCHAR"},
                    };
                } else if (sql.contains("v$dynamic_tables")) {
                    r.rows = {{"V$MEM_POOL"}};
                }
                return r;
            });
            const auto snap = quesail::collectMetadata(db, p, "SYS", cancel);
            QVERIFY(snap.verified);
            QCOMPARE(snap.schema, QStringLiteral("SYS"));
            QCOMPARE(snap.key, quesail::metadataKey(p, p.database, "SYS"));
            QVERIFY(snap.isSystemMetadataSnapshot());
            const auto it = std::find_if(snap.objects.cbegin(), snap.objects.cend(),
                                         [](const auto &o) { return o.name == "V$SESSIONS"; });
            QVERIFY(it != snap.objects.cend());
            QCOMPARE(it->columns.size(), 2);
            QVERIFY(std::any_of(snap.objects.cbegin(), snap.objects.cend(),
                                [](const auto &o) { return o.name == "V$MEM_POOL"; }));
        }
        // Oracle SYS aliases V_$SESSION -> V$SESSION and GV_$INSTANCE -> GV$INSTANCE.
        {
            quesail::ConnectionProfile p;
            p.id = "ora1"; p.driver = quesail::DatabaseKind::Oracle; p.database = "ORCL";
            MockDatabase db("Oracle 19c", [](const QString &) {
                quesail::QueryResult r;
                r.rows = {
                    {"V_$SESSION", 1, "SID", "NUMBER"},
                    {"V_$SESSION", 2, "SERIAL#", "NUMBER"},
                    {"GV_$INSTANCE", 1, "INST_ID", "NUMBER"},
                };
                return r;
            });
            const auto snap = quesail::collectMetadata(db, p, "SYS", cancel);
            QVERIFY(snap.verified);
            const auto vs = std::find_if(snap.objects.cbegin(), snap.objects.cend(),
                                         [](const auto &o) { return o.name == "V$SESSION"; });
            QVERIFY(vs != snap.objects.cend());
            QCOMPARE(vs->columns.size(), 2);
            QVERIFY(std::any_of(snap.objects.cbegin(), snap.objects.cend(),
                                [](const auto &o) { return o.name == "GV$INSTANCE"; }));
        }
        // SQL Server sys collects from sys.all_objects and sys.all_columns.
        {
            quesail::ConnectionProfile p;
            p.id = "ss1"; p.driver = quesail::DatabaseKind::SQLServer; p.database = "mydb";
            MockDatabase db("SQL Server 2022", [](const QString &sql) {
                quesail::QueryResult r;
                if (sql.contains("sys.all_objects") && !sql.contains("sys.all_columns"))
                    r.rows = {{"tables", "V"}};
                else if (sql.contains("sys.all_columns"))
                    r.rows = {{"tables", 1, "object_id", "int"}};
                return r;
            });
            const auto snap = quesail::collectMetadata(db, p, "sys", cancel);
            QVERIFY(snap.verified);
            QCOMPARE(snap.schema, QStringLiteral("sys"));
            QVERIFY(std::any_of(db.executedSqls.cbegin(), db.executedSqls.cend(),
                                [](const QString &s) { return s.contains("sys.all_objects"); }));
            QCOMPARE(snap.objects.size(), 1);
            QCOMPARE(snap.objects.front().columns.size(), 1);
        }
        // Db2 SYSCAT trims CHAR-padded names.
        {
            quesail::ConnectionProfile p;
            p.id = "db2-1"; p.driver = quesail::DatabaseKind::Db2; p.database = "SAMPLE";
            MockDatabase db("Db2 11.5", [](const QString &sql) {
                quesail::QueryResult r;
                if (sql.contains("SYSCAT.TABLES"))
                    r.rows = {{"TABLES   ", "V"}};
                else if (sql.contains("SYSCAT.COLUMNS"))
                    r.rows = {{"TABLES   ", 0, "TABNAME  ", "VARCHAR  "}};
                return r;
            });
            const auto snap = quesail::collectMetadata(db, p, "SYSCAT", cancel);
            QVERIFY(snap.verified);
            QCOMPARE(snap.objects.size(), 1);
            QCOMPARE(snap.objects.front().name, QStringLiteral("TABLES"));
            QCOMPARE(snap.objects.front().columns.size(), 1);
            QCOMPARE(snap.objects.front().columns.front().name, QStringLiteral("TABNAME"));
            QCOMPARE(snap.objects.front().columns.front().type, QStringLiteral("VARCHAR"));
        }
        // CockroachDB crdb_internal collects from pg_class + pg_attribute.
        {
            quesail::ConnectionProfile p;
            p.id = "crdb1"; p.driver = quesail::DatabaseKind::CockroachDb; p.database = "defaultdb";
            MockDatabase db("CockroachDB 24.1", [](const QString &sql) {
                quesail::QueryResult r;
                if (sql.contains("pg_catalog.pg_class") && !sql.contains("pg_attribute"))
                    r.rows = {{"tables", "v"}};
                else if (sql.contains("pg_attribute"))
                    r.rows = {{"tables", 1, "name", "text"}};
                return r;
            });
            const auto snap = quesail::collectMetadata(db, p, "crdb_internal", cancel);
            QVERIFY(snap.verified);
            QCOMPARE(snap.schema, QStringLiteral("crdb_internal"));
            QCOMPARE(snap.objects.size(), 1);
            QCOMPARE(snap.objects.front().columns.size(), 1);
        }
    }

    void activeSchemaAndDatabasePrioritizedInCompletion() {
        const auto indexOfLabel = [](const CompletionResult &res, std::string_view label) -> int {
            for (std::size_t i = 0; i < res.items.size(); ++i)
                if (res.items[i].label == label) return int(i);
            return -1;
        };

        // 1. Active-schema inference helper.
        {
            auto dm = makeSnapshot(quesail::DatabaseKind::Dameng, "DAMENG", "");
            dm->searchPath = {"SYSDBA"};
            QCOMPARE(quesail::effectiveCompletionSchema(*dm), QStringLiteral("SYSDBA"));

            auto ss = makeSnapshot(quesail::DatabaseKind::SQLServer, "mydb", "");
            ss->searchPath = {"dbo"};
            QCOMPARE(quesail::effectiveCompletionSchema(*ss), QStringLiteral("dbo"));

            auto pg = makeSnapshot(quesail::DatabaseKind::PostgreSQL, "appdb", "");
            pg->searchPath = {"pg_catalog", "public"};
            QCOMPARE(quesail::effectiveCompletionSchema(*pg), QStringLiteral("public"));

            auto db2 = makeSnapshot(quesail::DatabaseKind::Db2, "SAMPLE", "");
            db2->searchPath = {"DB2INST1"};
            QCOMPARE(quesail::effectiveCompletionSchema(*db2), QStringLiteral("DB2INST1"));
        }

        // 2. Dameng (DM_TEST2 + SYS): active schema objects rank before SYS dictionary views.
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::Dameng, "DAMENG", "DM_TEST2", true);
            primary->objects << makeRelation("DAMENG", "DM_TEST2", "Z_ORDERS", {{"ID", "INT"}}, "table");
            primary->objects << makeRelation("DAMENG", "DM_TEST2", "T_EMP", {{"EMP_ID", "INT"}}, "table");
            primary->objects << makeRelation("DAMENG", "DM_TEST2", "Z_SUMMARY_V", {{"CNT", "INT"}}, "view");
            quesail::MetadataObject fn;
            fn.kind = "function"; fn.database = "DAMENG"; fn.schema = "DM_TEST2"; fn.name = "FN_Z_CALC";
            fn.key = quesail::metadataObjectFingerprint(fn.kind, fn.schema, fn.name);
            primary->objects << fn;

            quesail::MetadataObject otherFn;
            otherFn.kind = "function"; otherFn.database = "DAMENG"; otherFn.schema = "OTHER"; otherFn.name = "FN_A_OTHER";
            otherFn.key = quesail::metadataObjectFingerprint(otherFn.kind, otherFn.schema, otherFn.name);
            primary->objects << otherFn;

            auto sys = makeSnapshot(quesail::DatabaseKind::Dameng, "DAMENG", "SYS", true);
            sys->objects << makeRelation("DAMENG", "SYS", "ALL_TABLES", {{"TABLE_NAME", "VARCHAR"}});
            sys->objects << makeRelation("DAMENG", "SYS", "DBA_SYS_PRIVS", {{"GRANTEE", "VARCHAR"}});
            sys->objects << makeRelation("DAMENG", "SYS", "V$SESSIONS", {{"SESS_ID", "BIGINT"}});

            quesail::MetadataCatalog catalog(primary, {sys});
            NameResolutionContext ctx;
            ctx.dialect = Dialect::Oracle; ctx.database = "DAMENG"; ctx.schema = "DM_TEST2";
            CompletionOptions opts; opts.language.extension = SqlExtension::Dameng;

            const std::string fromSql = "SELECT * FROM ";
            const auto fromRes = completeSql(Dialect::Oracle, fromSql, fromSql.size(), &catalog, ctx, opts);
            const int iZ = indexOfLabel(fromRes, "Z_ORDERS");
            const int iT = indexOfLabel(fromRes, "T_EMP");
            const int iSysAll = indexOfLabel(fromRes, "SYS.ALL_TABLES");
            const int iSysV = indexOfLabel(fromRes, "SYS.V$SESSIONS");
            QVERIFY(iZ >= 0 && iT >= 0 && iSysAll >= 0 && iSysV >= 0);
            QVERIFY(iZ < iSysAll);
            QVERIFY(iT < iSysAll);
            QVERIFY(iZ < iSysV);

            // Typing V$ still surfaces SYS.V$SESSIONS.
            const std::string vSql = "SELECT * FROM V$";
            const auto vRes = completeSql(Dialect::Oracle, vSql, vSql.size(), &catalog, ctx, opts);
            QVERIFY(indexOfLabel(vRes, "SYS.V$SESSIONS") >= 0);

            // Active schema == SYS ranks SYS views first.
            NameResolutionContext sysCtx = ctx; sysCtx.schema = "SYS";
            quesail::MetadataCatalog sysCatalog(sys, {primary});
            const auto sysFrom = completeSql(Dialect::Oracle, fromSql, fromSql.size(), &sysCatalog, sysCtx, opts);
            QVERIFY(indexOfLabel(sysFrom, "ALL_TABLES") >= 0);
            QVERIFY(indexOfLabel(sysFrom, "V$SESSIONS") >= 0);

            // DDL: DROP VIEW prefers active-schema view before SYS views.
            const std::string dropSql = "DROP VIEW ";
            const auto dropRes = completeSql(Dialect::Oracle, dropSql, dropSql.size(), &catalog, ctx, opts);
            const int dLocal = indexOfLabel(dropRes, "Z_SUMMARY_V");
            const int dSys = indexOfLabel(dropRes, "SYS.ALL_TABLES");
            QVERIFY(dLocal >= 0 && dSys >= 0);
            QVERIFY(dLocal < dSys);

            // Routines: SELECT prefers active-schema function before other-schema function.
            const std::string fnSql = "SELECT FN_";
            const auto fnRes = completeSql(Dialect::Oracle, fnSql, fnSql.size(), &catalog, ctx, opts);
            const int fLocal = indexOfLabel(fnRes, "FN_Z_CALC");
            const int fOther = indexOfLabel(fnRes, "OTHER.FN_A_OTHER");
            QVERIFY(fLocal >= 0 && fOther >= 0);
            QVERIFY(fLocal < fOther);
        }

        // 3. SQL Server (mydb/dbo + sales + sys): dbo > sales > sys.
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::SQLServer, "mydb", "dbo", false);
            primary->objects << makeRelation("mydb", "dbo", "z_users", {{"id", "int"}}, "table");
            primary->objects << makeRelation("mydb", "sales", "accounts", {{"id", "int"}}, "table");
            auto sys = makeSnapshot(quesail::DatabaseKind::SQLServer, "mydb", "sys", false);
            sys->objects << makeRelation("mydb", "sys", "all_objects", {{"object_id", "int"}});

            quesail::MetadataCatalog catalog(primary, {sys});
            NameResolutionContext ctx; ctx.dialect = Dialect::SQLServer; ctx.database = "mydb"; ctx.schema = "dbo";
            const std::string sql = "SELECT * FROM ";
            const auto res = completeSql(Dialect::SQLServer, sql, sql.size(), &catalog, ctx, {});
            const int iDbo = indexOfLabel(res, "z_users");
            const int iSales = indexOfLabel(res, "sales.accounts");
            const int iSys = indexOfLabel(res, "sys.all_objects");
            QVERIFY(iDbo >= 0 && iSales >= 0 && iSys >= 0);
            QVERIFY(iDbo < iSales);
            QVERIFY(iSales < iSys);
        }

        // 4. PostgreSQL (appdb/public + analytics + pg_catalog inserted FIRST).
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::PostgreSQL, "appdb", "public", true);
            primary->searchPath = {"pg_catalog", "public"};
            primary->objects << makeRelation("appdb", "pg_catalog", "pg_class", {{"relname", "name"}});
            primary->objects << makeRelation("appdb", "analytics", "a_events", {{"id", "int"}}, "table");
            primary->objects << makeRelation("appdb", "public", "z_items", {{"id", "int"}}, "table");

            quesail::MetadataCatalog catalog(primary);
            NameResolutionContext ctx; ctx.dialect = Dialect::PostgreSQL; ctx.database = "appdb"; ctx.schema = "public";
            const std::string sql = "SELECT * FROM ";
            const auto res = completeSql(Dialect::PostgreSQL, sql, sql.size(), &catalog, ctx, {});
            const int iPub = indexOfLabel(res, "z_items");
            const int iAna = indexOfLabel(res, "analytics.a_events");
            const int iPg = indexOfLabel(res, "pg_catalog.pg_class");
            QVERIFY(iPub >= 0 && iAna >= 0 && iPg >= 0);
            QVERIFY(iPub < iAna);
            QVERIFY(iAna < iPg);

            // Even with a tight limit, matchingRelations yields public before pg_catalog.
            const auto limited = catalog.matchingRelations(ctx, 1, {});
            QCOMPARE(limited.size(), std::size_t(1));
            QCOMPARE(limited.front().schema, std::string("public"));
        }

        // 5. IBM Db2 (SAMPLE/DB2INST1 + SYSCAT).
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::Db2, "SAMPLE", "DB2INST1", true);
            primary->objects << makeRelation("SAMPLE", "DB2INST1", "Z_ORDERS", {{"ID", "INT"}}, "table");
            auto syscat = makeSnapshot(quesail::DatabaseKind::Db2, "SAMPLE", "SYSCAT", true);
            syscat->objects << makeRelation("SAMPLE", "SYSCAT", "TABLES", {{"TABNAME", "VARCHAR"}});

            quesail::MetadataCatalog catalog(primary, {syscat});
            NameResolutionContext ctx; ctx.dialect = Dialect::Db2; ctx.database = "SAMPLE"; ctx.schema = "DB2INST1";
            const std::string sql = "SELECT * FROM ";
            const auto res = completeSql(Dialect::Db2, sql, sql.size(), &catalog, ctx, {});
            const int iUser = indexOfLabel(res, "Z_ORDERS");
            const int iSys = indexOfLabel(res, "SYSCAT.TABLES");
            QVERIFY(iUser >= 0 && iSys >= 0);
            QVERIFY(iUser < iSys);
        }

        // 6. MySQL (appdb + other_db + information_schema).
        {
            auto primary = makeSnapshot(quesail::DatabaseKind::MySQL, "appdb", "", false);
            primary->objects << makeRelation("appdb", "appdb", "z_orders", {{"id", "int"}}, "table");
            auto other = makeSnapshot(quesail::DatabaseKind::MySQL, "other_db", "", false);
            other->objects << makeRelation("other_db", "other_db", "a_users", {{"id", "int"}}, "table");
            auto info = makeSnapshot(quesail::DatabaseKind::MySQL, "information_schema", "", false);
            info->objects << makeRelation("information_schema", "information_schema", "TABLES", {{"TABLE_NAME", "varchar"}});

            quesail::MetadataCatalog catalog(primary, {other, info});
            NameResolutionContext ctx; ctx.dialect = Dialect::MySQL; ctx.database = "appdb";
            const std::string sql = "SELECT * FROM ";
            const auto res = completeSql(Dialect::MySQL, sql, sql.size(), &catalog, ctx, {});
            const int iApp = indexOfLabel(res, "z_orders");
            const int iOther = indexOfLabel(res, "other_db");
            const int iInfo = indexOfLabel(res, "information_schema");
            QVERIFY(iApp >= 0);
            if (iOther >= 0) QVERIFY(iApp < iOther);
            if (iInfo >= 0) QVERIFY(iApp < iInfo);
        }
    }

    void extendedCatalogMetadataProducesUsableSnapshot() {
        const auto cancel = std::make_shared<std::atomic_bool>(false);

        // Apache Doris: information_schema.tables/columns + mv_infos()
        {
            quesail::ConnectionProfile doris;
            doris.id = QStringLiteral("doris-usable-test");
            doris.driver = quesail::DatabaseKind::Doris;
            doris.database = QStringLiteral("demo_doris");

            MockDatabase db(QStringLiteral("5.7.99-Doris-4.1.3"), [](const QString &sql) {
                quesail::QueryResult result;
                if (sql.contains(QLatin1String("information_schema.tables"), Qt::CaseInsensitive)) {
                    result.rows = {{QStringLiteral("orders"), QStringLiteral("BASE TABLE")}};
                } else if (sql.contains(QLatin1String("information_schema.columns"), Qt::CaseInsensitive)) {
                    result.rows = {
                        {QStringLiteral("orders"), QStringLiteral("id"), QStringLiteral("BIGINT"), 1},
                        {QStringLiteral("orders"), QStringLiteral("amount"), QStringLiteral("DECIMAL(10,2)"), 2},
                    };
                }
                return result;
            });

            const auto snapshot = quesail::collectMetadata(db, doris, {}, cancel);
            QVERIFY(snapshot.verified);
            QVERIFY(snapshot.refreshedMs > 0);
            QVERIFY(snapshot.usable());
            QVERIFY(snapshot.tablesComplete);
            QVERIFY(snapshot.columnsComplete);
            QCOMPARE(snapshot.objects.size(), 1);
            QCOMPARE(snapshot.objects.first().name, QStringLiteral("orders"));
            QCOMPARE(snapshot.objects.first().columns.size(), 2);
        }

        // ClickHouse: system.tables + system.columns
        {
            quesail::ConnectionProfile clickhouse;
            clickhouse.id = QStringLiteral("clickhouse-usable-test");
            clickhouse.driver = quesail::DatabaseKind::ClickHouse;
            clickhouse.database = QStringLiteral("default");

            MockDatabase db(QStringLiteral("24.8.1"), [](const QString &sql) {
                quesail::QueryResult result;
                if (sql.contains(QLatin1String("system.tables"), Qt::CaseInsensitive)) {
                    result.rows = {{QStringLiteral("events"), QStringLiteral("TABLE"), QStringLiteral("MergeTree")}};
                } else if (sql.contains(QLatin1String("system.columns"), Qt::CaseInsensitive)) {
                    result.rows = {
                        {QStringLiteral("events"), QStringLiteral("ts"), QStringLiteral("DateTime"), 1},
                    };
                }
                return result;
            });

            const auto snapshot = quesail::collectMetadata(db, clickhouse, {}, cancel);
            QVERIFY(snapshot.verified);
            QVERIFY(snapshot.refreshedMs > 0);
            QVERIFY(snapshot.usable());
            QVERIFY(snapshot.tablesComplete);
            QVERIFY(snapshot.columnsComplete);
            QCOMPARE(snapshot.objects.size(), 1);
            QCOMPARE(snapshot.objects.first().name, QStringLiteral("events"));
        }
    }

    void metadataControllerRevalidatesWithoutInvalidatingAndBacksOff() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString dbPath = dir.filePath(QStringLiteral("items.sqlite"));
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            quesail::ConnectionProfile initProfile;
            initProfile.id = QStringLiteral("sqlite-init");
            initProfile.driver = quesail::DatabaseKind::SQLite;
            initProfile.database = dbPath;
            auto db = quesail::connectDatabase(initProfile);
            const auto created = db->execute(QStringLiteral("CREATE TABLE items(id INTEGER PRIMARY KEY);"),
                                             {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }

        const QString corruptPath = dir.filePath(QStringLiteral("corrupt.sqlite"));
        {
            QFile badFile(corruptPath);
            QVERIFY(badFile.open(QIODevice::WriteOnly));
            badFile.write("not a valid sqlite database");
        }

        quesail::ConnectionProfile goodProfile;
        goodProfile.id = QStringLiteral("sqlite-good");
        goodProfile.driver = quesail::DatabaseKind::SQLite;
        goodProfile.database = dbPath;

        quesail::ConnectionProfile badProfile;
        badProfile.id = QStringLiteral("sqlite-bad");
        badProfile.driver = quesail::DatabaseKind::SQLite;
        badProfile.database = corruptPath;

        QVector<quesail::ConnectionProfile> profiles{goodProfile, badProfile};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, dir.filePath(QStringLiteral("cache.sqlite")), true);

        QSignalSpy invalidatedSpy(&service, &quesail::QueryService::metadataInvalidated);
        QSignalSpy completedSpy(&service, &quesail::QueryService::metadataCompleted);

        // Background metadata refresh must use Revalidate and never emit metadataInvalidated.
        // First request primes the miss from disk cache; second request runs the live refresh.
        QVERIFY(controller.requestAssistantObjects(goodProfile, goodProfile.database, {}));
        QTRY_COMPARE_WITH_TIMEOUT(completedSpy.count(), 1, 5000);
        QVERIFY(controller.requestAssistantObjects(goodProfile, goodProfile.database, {}));
        QTRY_COMPARE_WITH_TIMEOUT(completedSpy.count(), 2, 5000);
        const auto goodSnap = controller.snapshot(goodProfile, goodProfile.database, {});
        QVERIFY(goodSnap && goodSnap->usable());
        QCOMPARE(invalidatedSpy.count(), 0);

        // Failed / unusable live refresh must back off instead of tight-looping.
        completedSpy.clear();
        QVERIFY(controller.requestAssistantObjects(badProfile, badProfile.database, {}));
        QTRY_COMPARE_WITH_TIMEOUT(completedSpy.count(), 1, 5000);
        QVERIFY(controller.requestAssistantObjects(badProfile, badProfile.database, {}));
        QTRY_COMPARE_WITH_TIMEOUT(completedSpy.count(), 2, 5000);
        QCOMPARE(invalidatedSpy.count(), 0);
        QVERIFY(!controller.requestAssistantObjects(badProfile, badProfile.database, {}));
        QTest::qWait(250);
        QCOMPARE(completedSpy.count(), 2);
    }

    void emptyScopeMetadataReturnsVerifiedIncompleteSnapshotAndSkipsBigQueryRefresh() {
        const auto cancel = std::make_shared<std::atomic_bool>(false);

        // Doris with empty active database scope.
        {
            quesail::ConnectionProfile doris;
            doris.id = QStringLiteral("doris-empty-scope");
            doris.driver = quesail::DatabaseKind::Doris;
            MockDatabase db(QStringLiteral("5.7.99-Doris-4.1.3"), [](const QString &) {
                quesail::QueryResult result;
                result.rows = {{QString()}};
                return result;
            });
            const auto snapshot = quesail::collectMetadata(db, doris, {}, cancel);
            QVERIFY(snapshot.verified);
            QVERIFY(snapshot.refreshedMs > 0);
            QVERIFY(snapshot.usable());
            QVERIFY(!snapshot.tablesComplete);
            QVERIFY(!snapshot.columnsComplete);
            QVERIFY(snapshot.objects.isEmpty());
        }

        // Snowflake with empty current database scope.
        {
            quesail::ConnectionProfile snowflake;
            snowflake.id = QStringLiteral("snowflake-empty-scope");
            snowflake.driver = quesail::DatabaseKind::Snowflake;
            MockDatabase db(QStringLiteral("8.40.0"), [](const QString &) {
                quesail::QueryResult result;
                result.rows = {{QString()}};
                return result;
            });
            const auto snapshot = quesail::collectMetadata(db, snowflake, {}, cancel);
            QVERIFY(snapshot.verified);
            QVERIFY(snapshot.refreshedMs > 0);
            QVERIFY(snapshot.usable());
            QVERIFY(!snapshot.tablesComplete);
            QVERIFY(snapshot.objects.isEmpty());
        }

        // BigQuery without a dataset executes zero SQL and skips live refresh.
        {
            quesail::ConnectionProfile bq;
            bq.id = QStringLiteral("bq-no-dataset");
            bq.driver = quesail::DatabaseKind::BigQuery;
            bq.database = QStringLiteral("my_project");
            MockDatabase db(QStringLiteral("BigQuery"), [](const QString &) {
                return quesail::QueryResult{};
            });
            const auto snapshot = quesail::collectMetadata(db, bq, {}, cancel);
            QVERIFY(snapshot.verified);
            QVERIFY(snapshot.refreshedMs > 0);
            QVERIFY(snapshot.usable());
            QVERIFY(!snapshot.tablesComplete);
            QVERIFY(db.executedSqls.isEmpty());

            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QVector<quesail::ConnectionProfile> profiles{bq};
            quesail::QueryService service;
            QTabWidget tabs;
            MetadataController controller(service, tabs, profiles, dir.filePath(QStringLiteral("cache.sqlite")), true);
            QSignalSpy completedSpy(&service, &quesail::QueryService::metadataCompleted);
            QVERIFY(controller.requestAssistantObjects(bq, bq.database, {}));
            QTRY_COMPARE_WITH_TIMEOUT(completedSpy.count(), 1, 5000);
            QVERIFY(!controller.requestAssistantObjects(bq, bq.database, {}));
            QTest::qWait(150);
            QCOMPARE(completedSpy.count(), 1);
        }
    }

    void olapCatalogCountsCoalesceRelationQueries() {
        const auto cancel = std::make_shared<std::atomic_bool>(false);
        quesail::ConnectionProfile doris;
        doris.id = QStringLiteral("doris-coalesce-test");
        doris.driver = quesail::DatabaseKind::Doris;
        doris.database = QStringLiteral("demo_doris");

        auto makeFolder = [&](const QString &kind) {
            quesail::CatalogNode node;
            node.kind = kind;
            node.database = QStringLiteral("demo_doris");
            node.name = kind;
            node.expandable = true;
            return node;
        };
        const QVector<quesail::CatalogNode> folders{
            makeFolder(QStringLiteral("tables")),
            makeFolder(QStringLiteral("views")),
            makeFolder(QStringLiteral("materializedViews")),
            makeFolder(QStringLiteral("functions")),
        };

        MockDatabase db(QStringLiteral("5.7.99-Doris-4.1.3"), [](const QString &sql) {
            quesail::QueryResult result;
            if (sql.contains(QLatin1String("mv_infos"), Qt::CaseInsensitive)) {
                result.rows = {{QStringLiteral("mv_daily_sales")}};
            } else if (sql.contains(QLatin1String("information_schema.tables"), Qt::CaseInsensitive)) {
                result.rows = {
                    {QStringLiteral("orders"), QStringLiteral("BASE TABLE")},
                    {QStringLiteral("v_orders"), QStringLiteral("VIEW")},
                    {QStringLiteral("mv_daily_sales"), QStringLiteral("BASE TABLE")},
                };
            } else if (sql.contains(QLatin1String("SHOW FULL FUNCTIONS"), Qt::CaseInsensitive)) {
                result.rows = {{QStringLiteral("fn_a")}, {QStringLiteral("fn_b")}};
            }
            return result;
        });

        const auto counts = quesail::countCatalogChildren(db, doris, folders, false, cancel);
        QCOMPARE(counts.size(), 4);
        QCOMPARE(counts[0].count, 1);
        QCOMPARE(counts[1].count, 1);
        QCOMPARE(counts[2].count, 1);

        int mvQueries = 0;
        int tableQueries = 0;
        for (const QString &sql : db.executedSqls) {
            if (sql.contains(QLatin1String("mv_infos"), Qt::CaseInsensitive)) ++mvQueries;
            if (sql.contains(QLatin1String("information_schema.tables"), Qt::CaseInsensitive)) ++tableQueries;
        }
        QCOMPARE(mvQueries, 1);
        QCOMPARE(tableQueries, 1);
    }

    void postgresCollectMetadataExcludesTableRowTypes() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("pg-row-type-test");
        profile.driver = quesail::DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("app");

        bool sawRelkindFilter = false;
        MockDatabase db(QStringLiteral("16.4"), [&](const QString &sql) {
            quesail::QueryResult result;
            if (sql.contains(QLatin1String("pg_type t"), Qt::CaseInsensitive) &&
                sql.contains(QLatin1String("'type'"), Qt::CaseInsensitive)) {
                sawRelkindFilter = sql.contains(QLatin1String("LEFT JOIN pg_class rc ON rc.oid=t.typrelid"), Qt::CaseInsensitive) &&
                                   sql.contains(QLatin1String("(t.typtype IN('d','e','r','m') OR (t.typtype='c' AND rc.relkind='c'))"), Qt::CaseInsensitive);
                result.rows = {
                    {QStringLiteral("public"), QStringLiteral("status_enum"), QStringLiteral("type"), QString{}, QStringLiteral("1001")},
                };
            }
            return result;
        });

        const auto snap = quesail::collectMetadata(db, profile, QStringLiteral("public"), quesail::cancellation(), false);
        QVERIFY(sawRelkindFilter);
        const bool hasTableRowType = std::any_of(snap.objects.cbegin(), snap.objects.cend(), [](const auto &obj) {
            return obj.kind == QLatin1String("type") && obj.name == QLatin1String("aaaa");
        });
        QVERIFY(!hasTableRowType);
    }

    void postgresDropTypeCompletionPrunesStaleTableRowTypes() {
        auto snapshot = std::make_shared<quesail::MetadataSnapshot>();
        snapshot->profileId = QStringLiteral("pg-stale-cache");
        snapshot->driver = quesail::DatabaseKind::PostgreSQL;
        snapshot->database = QStringLiteral("app");
        snapshot->schema = QStringLiteral("public");
        snapshot->searchPath = QStringList{QStringLiteral("public")};
        snapshot->verified = true;
        snapshot->tablesComplete = true;
        snapshot->columnsComplete = true;

        snapshot->objects.push_back(makeRelation(QStringLiteral("app"), QStringLiteral("public"),
                                                 QStringLiteral("aaaa"), {{QStringLiteral("id"), QStringLiteral("int4")}},
                                                 QStringLiteral("table")));
        quesail::MetadataObject leakedType;
        leakedType.kind = QStringLiteral("type");
        leakedType.database = QStringLiteral("app");
        leakedType.schema = QStringLiteral("public");
        leakedType.name = QStringLiteral("aaaa");
        leakedType.key = quesail::metadataObjectFingerprint(leakedType.kind, leakedType.schema, leakedType.name);
        snapshot->objects.push_back(leakedType);

        quesail::MetadataObject realEnum;
        realEnum.kind = QStringLiteral("type");
        realEnum.database = QStringLiteral("app");
        realEnum.schema = QStringLiteral("public");
        realEnum.name = QStringLiteral("status_enum");
        realEnum.type = QStringLiteral("postgres-enum");
        realEnum.key = quesail::metadataObjectFingerprint(realEnum.kind, realEnum.schema, realEnum.name);
        snapshot->objects.push_back(realEnum);

        quesail::MetadataCatalog catalog(snapshot);
        NameResolutionContext ctx;
        ctx.dialect = Dialect::PostgreSQL;
        ctx.database = "app";
        ctx.schema = "public";
        CompletionOptions opts;
        const std::string sql = "DROP TYPE ";
        const auto res = completeSql(Dialect::PostgreSQL, sql, sql.size(), &catalog, ctx, opts);

        bool foundAaaa = false;
        bool foundStatusEnum = false;
        for (const auto &item : res.items) {
            if (item.label == "aaaa" || item.insertText == "aaaa") foundAaaa = true;
            if (item.label == "status_enum" || item.insertText == "status_enum") foundStatusEnum = true;
        }
        QVERIFY(!foundAaaa);
        QVERIFY(foundStatusEnum);
    }

    void openGaussEmptySchemaFallbackFeedsCompletionUntilExactSchemaReady() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cachePath = dir.filePath(QStringLiteral("cache.sqlite"));

        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("opengauss-fallback-test");
        profile.name = QStringLiteral("openGauss Fallback");
        profile.driver = quesail::DatabaseKind::OpenGauss;
        profile.database = QStringLiteral("test");

        auto emptySchemaSnap = std::make_shared<quesail::MetadataSnapshot>();
        emptySchemaSnap->profileId = profile.id;
        emptySchemaSnap->identity = quesail::metadataIdentity(profile);
        emptySchemaSnap->driver = profile.driver;
        emptySchemaSnap->database = QStringLiteral("test");
        emptySchemaSnap->schema = QString{};
        emptySchemaSnap->key = quesail::metadataKey(profile, QStringLiteral("test"), {});
        emptySchemaSnap->searchPath = QStringList{QStringLiteral("public")};
        emptySchemaSnap->verified = true;
        emptySchemaSnap->tablesComplete = true;
        emptySchemaSnap->columnsComplete = true;
        emptySchemaSnap->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        emptySchemaSnap->objects.push_back(makeRelation(QStringLiteral("test"), QStringLiteral("public"),
                                                        QStringLiteral("orders"),
                                                        {{QStringLiteral("id"), QStringLiteral("int4")}},
                                                        QStringLiteral("table")));
        {
            quesail::MetadataStore store(cachePath);
            store.replace(*emptySchemaSnap);
        }

        QVERIFY(quesail::metadataSnapshotCoversSchema(*emptySchemaSnap, QStringLiteral("public")));
        QVERIFY(!quesail::metadataSnapshotCoversSchema(*emptySchemaSnap, QStringLiteral("other_schema")));

        QVector<quesail::ConnectionProfile> profiles{profile};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, false);

        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        pane->profileId = profile.id;
        pane->database = QStringLiteral("test");
        pane->schema = QStringLiteral("public");
        pane->editor->setDiagnosticContext(profile.driver, pane->database, pane->schema);
        tabs.addTab(pane, QStringLiteral("Query"));
        controller.updateContext(*pane);

        auto *completion = pane->editor->findChild<SqlCompletionController *>();
        QVERIFY(completion != nullptr);
        QSignalSpy ready(completion, &SqlCompletionController::ready);

        pane->editor->setPlainText(QStringLiteral("select * FROM or"));
        pane->editor->moveCursor(QTextCursor::End);
        auto hasOrders = [&] {
            ready.clear();
            completion->request(SqlCompletionController::Activation::Manual);
            if (!ready.wait(2000)) return false;
            const auto res = qvariant_cast<EditorCompletionResult>(ready.last().at(0));
            return std::any_of(res.items.cbegin(), res.items.cend(), [](const auto &item) {
                return item.label.compare(QLatin1String("orders"), Qt::CaseInsensitive) == 0 &&
                       item.kind == QLatin1String("table");
            });
        };
        QTRY_VERIFY_WITH_TIMEOUT(hasOrders(), 5000);
        // Diagnostics/compilerMetadata_ must stay isolated until exact (test, "public") arrives.
        QVERIFY(pane->editor->compilerMetadataSnapshot() == nullptr);

        // A snapshot from a different non-empty schema ("sales") must still be rejected.
        auto salesSnap = std::make_shared<quesail::MetadataSnapshot>(*emptySchemaSnap);
        salesSnap->schema = QStringLiteral("sales");
        salesSnap->key = quesail::metadataKey(profile, QStringLiteral("test"), QStringLiteral("sales"));
        salesSnap->objects.clear();
        salesSnap->objects.push_back(makeRelation(QStringLiteral("test"), QStringLiteral("sales"),
                                                  QStringLiteral("sales_orders"),
                                                  {{QStringLiteral("id"), QStringLiteral("int4")}},
                                                  QStringLiteral("table")));
        pane->editor->setMetadataSnapshot(salesSnap);
        QVERIFY(pane->editor->compilerMetadataSnapshot() == nullptr);
        ready.clear();
        completion->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty(), 2000);
        const auto afterSales = qvariant_cast<EditorCompletionResult>(ready.last().at(0));
        QVERIFY(std::any_of(afterSales.items.cbegin(), afterSales.items.cend(), [](const auto &item) {
            return item.label.compare(QLatin1String("orders"), Qt::CaseInsensitive) == 0;
        }));
        QVERIFY(std::none_of(afterSales.items.cbegin(), afterSales.items.cend(), [](const auto &item) {
            return item.label.compare(QLatin1String("sales_orders"), Qt::CaseInsensitive) == 0;
        }));
    }

    void sessionLocalAndTransactionKeepCompletionWhileIsolatingDiagnostics() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cachePath = dir.filePath(QStringLiteral("cache.sqlite"));

        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("opengauss-session-test");
        profile.name = QStringLiteral("openGauss Session");
        profile.driver = quesail::DatabaseKind::OpenGauss;
        profile.database = QStringLiteral("test");

        auto snap = std::make_shared<quesail::MetadataSnapshot>();
        snap->profileId = profile.id;
        snap->identity = quesail::metadataIdentity(profile);
        snap->driver = profile.driver;
        snap->database = QStringLiteral("test");
        snap->schema = QStringLiteral("public");
        snap->key = quesail::metadataKey(profile, QStringLiteral("test"), QStringLiteral("public"));
        snap->searchPath = QStringList{QStringLiteral("public")};
        snap->verified = true;
        snap->tablesComplete = true;
        snap->columnsComplete = true;
        snap->routinesComplete = true;
        snap->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snap->objects.push_back(makeRelation(QStringLiteral("test"), QStringLiteral("public"),
                                             QStringLiteral("orders"),
                                             {{QStringLiteral("id"), QStringLiteral("int4")}},
                                             QStringLiteral("table")));
        {
            quesail::MetadataStore store(cachePath);
            store.replace(*snap);
        }

        QVector<quesail::ConnectionProfile> profiles{profile};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, false);

        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        pane->profileId = profile.id;
        pane->database = QStringLiteral("test");
        pane->schema = QStringLiteral("public");
        pane->editor->setDiagnosticContext(profile.driver, pane->database, pane->schema);
        tabs.addTab(pane, QStringLiteral("Query"));
        controller.updateContext(*pane);

        QTRY_VERIFY_WITH_TIMEOUT(pane->editor->compilerMetadataSnapshot() != nullptr, 5000);
        auto *completion = pane->editor->findChild<SqlCompletionController *>();
        QVERIFY(completion != nullptr);
        QSignalSpy ready(completion, &SqlCompletionController::ready);

        auto completionHasOrders = [&] {
            pane->editor->setPlainText(QStringLiteral("select * FROM or"));
            pane->editor->moveCursor(QTextCursor::End);
            ready.clear();
            completion->request(SqlCompletionController::Activation::Manual);
            if (!ready.wait(2000)) return false;
            const auto res = qvariant_cast<EditorCompletionResult>(ready.last().at(0));
            return std::any_of(res.items.cbegin(), res.items.cend(), [](const auto &item) {
                return item.label.compare(QLatin1String("orders"), Qt::CaseInsensitive) == 0;
            });
        };

        pane->editor->setMetadataSnapshot(snap);
        pane->editor->setPlainText(QStringLiteral("SELECT absent FROM public.orders"));
        QTRY_VERIFY_WITH_TIMEOUT(!pane->editor->diagnostics().isEmpty(), 4000);
        QVERIFY(completionHasOrders());

        // sessionContextChanged isolates diagnostics but preserves completion.
        pane->sessionContextChanged = true;
        controller.updateContext(*pane);
        QVERIFY(pane->editor->compilerMetadataSnapshot() == nullptr);
        QVERIFY(pane->editor->diagnostics().isEmpty());
        QVERIFY(completionHasOrders());

        // Active transaction isolates diagnostics but preserves completion.
        pane->sessionContextChanged = false;
        pane->transactionState = quesail::TransactionState::Active;
        controller.updateContext(*pane);
        QVERIFY(pane->editor->compilerMetadataSnapshot() == nullptr);
        QVERIFY(pane->editor->diagnostics().isEmpty());
        QVERIFY(completionHasOrders());
    }

    void universalEmptySchemaFallbackWorksAcrossNonPostgresDrivers() {
        auto makeEmptySnap = [](quesail::DatabaseKind driver, const QString &db,
                                const QStringList &path, const QString &objSchema) {
            auto s = std::make_shared<quesail::MetadataSnapshot>();
            s->profileId = QStringLiteral("fallback-test");
            s->driver = driver;
            s->database = db;
            s->schema = QString{};
            s->searchPath = path;
            s->verified = true;
            s->tablesComplete = true;
            s->columnsComplete = true;
            s->refreshedMs = QDateTime::currentMSecsSinceEpoch();
            if (!objSchema.isEmpty())
                s->objects.push_back(makeRelation(db, objSchema, QStringLiteral("orders"),
                                                  {{QStringLiteral("id"), QStringLiteral("int")}},
                                                  QStringLiteral("table")));
            return s;
        };

        QVERIFY(quesail::metadataSnapshotCoversSchema(
            *makeEmptySnap(quesail::DatabaseKind::Oracle, QStringLiteral("ORCL"),
                           QStringList{QStringLiteral("HR")}, {}), QStringLiteral("hr")));
        QVERIFY(!quesail::metadataSnapshotCoversSchema(
            *makeEmptySnap(quesail::DatabaseKind::Oracle, QStringLiteral("ORCL"),
                           QStringList{QStringLiteral("HR")}, {}), QStringLiteral("SCOTT")));
        QVERIFY(quesail::metadataSnapshotCoversSchema(
            *makeEmptySnap(quesail::DatabaseKind::Dameng, QStringLiteral("DM"),
                           QStringList{QStringLiteral("SYSDBA")}, {}), QStringLiteral("sysdba")));
        QVERIFY(quesail::metadataSnapshotCoversSchema(
            *makeEmptySnap(quesail::DatabaseKind::SQLServer, QStringLiteral("app"),
                           QStringList{}, QStringLiteral("dbo")), QStringLiteral("DBO")));
        QVERIFY(quesail::metadataSnapshotCoversSchema(
            *makeEmptySnap(quesail::DatabaseKind::DuckDb, QStringLiteral("mem"),
                           QStringList{QStringLiteral("main")}, {}), QStringLiteral("main")));
        QVERIFY(quesail::metadataSnapshotCoversSchema(
            *makeEmptySnap(quesail::DatabaseKind::Snowflake, QStringLiteral("DW"),
                           QStringList{}, QStringLiteral("PUBLIC")), QStringLiteral("public")));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cachePath = dir.filePath(QStringLiteral("oracle-fallback.sqlite"));
        quesail::ConnectionProfile oracle;
        oracle.id = QStringLiteral("oracle-fallback-test");
        oracle.name = QStringLiteral("Oracle Fallback");
        oracle.driver = quesail::DatabaseKind::Oracle;
        oracle.database = QStringLiteral("ORCL");

        auto snap = makeEmptySnap(oracle.driver, oracle.database,
                                  QStringList{QStringLiteral("HR")}, QStringLiteral("HR"));
        snap->profileId = oracle.id;
        snap->identity = quesail::metadataIdentity(oracle);
        snap->key = quesail::metadataKey(oracle, oracle.database, {});
        {
            quesail::MetadataStore store(cachePath);
            store.replace(*snap);
        }
        QVector<quesail::ConnectionProfile> profiles{oracle};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, false);
        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        pane->profileId = oracle.id;
        pane->database = oracle.database;
        pane->schema = QStringLiteral("HR");
        pane->editor->setDiagnosticContext(oracle.driver, pane->database, pane->schema);
        tabs.addTab(pane, QStringLiteral("Oracle Query"));
        controller.updateContext(*pane);

        QTRY_COMPARE_WITH_TIMEOUT(pane->editor->metadataAvailability().state,
                                  MetadataAvailabilityState::Fallback, 5000);
        QVERIFY(pane->editor->compilerMetadataSnapshot() == nullptr);
        QVERIFY(pane->editor->metadataAvailability().diagnosticReport.contains(QLatin1String("fallback(db,\"\")=HIT")));
    }

    void metadataAvailabilityStatesForceRefreshAndTraceEvents() {
        quesail::clearMetadataTraceEvents();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cachePath = dir.filePath(QStringLiteral("avail.sqlite"));

        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("avail-test-pg");
        profile.name = QStringLiteral("Avail PG");
        profile.driver = quesail::DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("app");

        QVector<quesail::ConnectionProfile> profiles{profile};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, true);
        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        pane->profileId = profile.id;
        pane->database = QStringLiteral("app");
        pane->schema = QStringLiteral("public");
        pane->editor->setDiagnosticContext(profile.driver, pane->database, pane->schema);
        tabs.addTab(pane, QStringLiteral("PG Query"));
        controller.updateContext(*pane);

        const auto info = pane->editor->metadataAvailability();
        QCOMPARE(info.state, MetadataAvailabilityState::Disconnected);
        QVERIFY(info.isAttention);
        QVERIFY(!info.completionHint.isEmpty());
        QVERIFY(info.diagnosticReport.contains(QLatin1String("connected=false")));

        SqlCompletionPopup popup;
        popup.setMetadataHint(info.completionHint, info.isAttention);
        QCOMPARE(popup.metadataHint(), info.completionHint);

        tabs.resize(640, 480);
        tabs.show();
        pane->editor->setFocus();
        QVERIFY(QTest::qWaitForWindowExposed(&tabs));
        pane->editor->showCompletionInfoBanner(info.completionHint, true);
        auto *banner = pane->editor->findChild<QLabel *>(QStringLiteral("sqlCompletionLoading"));
        QVERIFY(banner != nullptr);
        QVERIFY(!banner->text().isEmpty());

        pane->transactionState = quesail::TransactionState::Active;
        controller.updateContext(*pane);
        QCOMPARE(pane->editor->metadataAvailability().state,
                 MetadataAvailabilityState::PausedInTransaction);

        pane->transactionState = quesail::TransactionState::Idle;
        controller.forceRefreshEditor(pane->editor);
        const auto traces = quesail::recentMetadataTraceEvents(32);
        QVERIFY(std::any_of(traces.cbegin(), traces.cend(), [](const QString &line) {
            return line.contains(QLatin1String("metadata.force_refresh"));
        }));

        const auto summaries = controller.scopeSummaries();
        QCOMPARE(summaries.size(), 0);
    }

    void memoryMonitorDialogDisplaysMetadataScopesAndTrace() {
        quesail::clearMetadataTraceEvents();
        quesail::recordMetadataTraceEvent(QStringLiteral("metadata.cache_miss"),
                                          QStringLiteral("driver=postgresql scope=app.public"));
        int refreshClicks = 0;
        MemoryMonitorDialog dialog(
            [] {
                WorkspaceMemorySnapshot snap;
                MetadataScopeRow row;
                row.connection = QStringLiteral("Local PG");
                row.driver = QStringLiteral("PostgreSQL");
                row.database = QStringLiteral("app");
                row.schema = QStringLiteral("public");
                row.objectCount = 12;
                row.columnCount = 64;
                row.estimatedBytes = 4096;
                row.state = QStringLiteral("有效");
                row.remainingTtlSec = 240;
                snap.metadataScopes.push_back(row);
                return snap;
            },
            [] { return QString{}; },
            [] { return QString{}; },
            nullptr,
            [&] {
                ++refreshClicks;
                return QStringLiteral("triggered");
            });
        dialog.refreshOverview();
        auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("metadataScopesTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("Local PG"));
        QCOMPARE(table->item(0, 2)->text(), QStringLiteral("app.public"));

        auto *trace = dialog.findChild<QPlainTextEdit *>(QStringLiteral("metadataTraceView"));
        QVERIFY(trace != nullptr);
        QVERIFY(trace->toPlainText().contains(QLatin1String("metadata.cache_miss")));

        auto *refreshBtn = dialog.findChild<QToolButton *>(QStringLiteral("refreshCurrentMetadataCacheButton"));
        QVERIFY(refreshBtn != nullptr);
        refreshBtn->click();
        QCOMPARE(refreshClicks, 1);
    }

    void crossDatabaseCacheKeyEdgeCasesCovered() {
        quesail::clearMetadataTraceEvents();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cachePath = dir.filePath(QStringLiteral("edge.sqlite"));

        auto seed = [&](const quesail::ConnectionProfile &p, const QString &db, const QString &schema,
                        const QString &tableName, bool caseSensitive = true) {
            auto s = std::make_shared<quesail::MetadataSnapshot>();
            s->profileId = p.id;
            s->identity = quesail::metadataIdentity(p);
            s->driver = p.driver;
            s->database = db;
            s->schema = schema;
            s->caseSensitive = caseSensitive;
            s->key = quesail::metadataKey(p, db, schema);
            s->searchPath = QStringList{schema};
            s->verified = true;
            s->tablesComplete = true;
            s->columnsComplete = true;
            s->refreshedMs = QDateTime::currentMSecsSinceEpoch();
            s->objects.push_back(makeRelation(db, schema, tableName,
                                              {{QStringLiteral("id"), QStringLiteral("int")}},
                                              QStringLiteral("table")));
            quesail::MetadataStore store(cachePath);
            store.replace(*s);
            return s;
        };

        // 1. BigQuery project.dataset normalization.
        quesail::ConnectionProfile bq;
        bq.id = QStringLiteral("bq-edge");
        bq.driver = quesail::DatabaseKind::BigQuery;
        bq.database = QStringLiteral("my_proj.analytics");
        seed(bq, QStringLiteral("my_proj"), QStringLiteral("analytics"), QStringLiteral("events"));

        // 2. Oracle case-insensitive schema match ("HR" -> "hr").
        quesail::ConnectionProfile ora;
        ora.id = QStringLiteral("ora-edge");
        ora.driver = quesail::DatabaseKind::Oracle;
        ora.database = QStringLiteral("ORCL");
        seed(ora, QStringLiteral("ORCL"), QStringLiteral("HR"), QStringLiteral("employees"));
        auto scottSnap = seed(ora, QStringLiteral("ORCL"), QStringLiteral("SCOTT"), QStringLiteral("bonus"));

        // 3. Reverse default-schema fallback (PostgreSQL "public" -> "").
        quesail::ConnectionProfile pg;
        pg.id = QStringLiteral("pg-edge");
        pg.driver = quesail::DatabaseKind::PostgreSQL;
        pg.database = QStringLiteral("test");
        seed(pg, QStringLiteral("test"), QStringLiteral("public"), QStringLiteral("orders"));
        auto salesSnap = seed(pg, QStringLiteral("test"), QStringLiteral("sales"), QStringLiteral("invoices"));

        QVector<quesail::ConnectionProfile> profiles{bq, ora, pg};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, false);

        // BigQuery tab with empty pane->schema resolves to ("my_proj", "analytics").
        auto *bqPane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        bqPane->profileId = bq.id;
        bqPane->database = bq.database;
        bqPane->schema.clear();
        bqPane->editor->setDiagnosticContext(bq.driver, QStringLiteral("my_proj"), QStringLiteral("analytics"));
        tabs.addTab(bqPane, QStringLiteral("BQ"));
        controller.updateContext(*bqPane);
        QTRY_VERIFY_WITH_TIMEOUT(controller.snapshot(bq, QStringLiteral("my_proj"), QStringLiteral("analytics")) != nullptr, 5000);

        // Warm ("ORCL", "HR") into MetadataController's memory cache (as if an earlier tab loaded it).
        QVERIFY(controller.requestAssistantObjects(ora, QStringLiteral("ORCL"), QStringLiteral("HR")));
        QTRY_VERIFY_WITH_TIMEOUT(controller.snapshot(ora, QStringLiteral("ORCL"), QStringLiteral("HR")) != nullptr, 5000);

        // Oracle tab with schema "hr" reuses cached ("ORCL", "HR") for completion only.
        auto *oraPane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        oraPane->profileId = ora.id;
        oraPane->database = QStringLiteral("ORCL");
        oraPane->schema = QStringLiteral("hr");
        oraPane->editor->setDiagnosticContext(ora.driver, QStringLiteral("ORCL"), QStringLiteral("hr"));
        tabs.addTab(oraPane, QStringLiteral("Oracle"));
        controller.updateContext(*oraPane);
        QTRY_COMPARE_WITH_TIMEOUT(oraPane->editor->metadataAvailability().state,
                                  MetadataAvailabilityState::Fallback, 5000);
        QVERIFY(oraPane->editor->compilerMetadataSnapshot() == nullptr);
        QVERIFY(oraPane->editor->metadataAvailability().diagnosticReport.contains(QLatin1String("fallback(case)=HIT")));
        // Wrong schema ("SCOTT") must be rejected universally and recorded in trace log.
        oraPane->editor->setMetadataSnapshot(scottSnap);
        const auto traces = quesail::recentMetadataTraceEvents(32);
        QVERIFY(std::any_of(traces.cbegin(), traces.cend(), [](const QString &line) {
            return line.contains(QLatin1String("metadata.snapshot_rejected"));
        }));

        // PostgreSQL tab with empty schema reuses cached ("test", "public") for completion only.
        auto *pgPane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        pgPane->profileId = pg.id;
        pgPane->database = QStringLiteral("test");
        pgPane->schema.clear();
        pgPane->editor->setDiagnosticContext(pg.driver, QStringLiteral("test"), {});
        tabs.addTab(pgPane, QStringLiteral("PG"));
        controller.updateContext(*pgPane);
        QTRY_COMPARE_WITH_TIMEOUT(pgPane->editor->metadataAvailability().state,
                                  MetadataAvailabilityState::Fallback, 5000);
        QVERIFY(pgPane->editor->compilerMetadataSnapshot() == nullptr);
        QVERIFY(pgPane->editor->metadataAvailability().diagnosticReport.contains(QLatin1String("fallback(defaultSchema)=HIT")));
        // Non-default schema ("sales") must NOT leak into empty schema.
        pgPane->editor->setMetadataSnapshot(salesSnap);
        QVERIFY(pgPane->editor->compilerMetadataSnapshot() == nullptr);

        // SqlCompletionController accepts case-insensitive database match when !caseSensitive.
        quesail::ConnectionProfile ms;
        ms.id = QStringLiteral("ms-edge");
        ms.driver = quesail::DatabaseKind::SQLServer;
        ms.database = QStringLiteral("App");
        auto msSnap = seed(ms, QStringLiteral("App"), QStringLiteral("dbo"), QStringLiteral("users"), false);
        SqlEditor msEditor;
        msEditor.setDiagnosticContext(quesail::DatabaseKind::SQLServer, QStringLiteral("app"), QStringLiteral("dbo"));
        msEditor.setMetadataSnapshot(msSnap, {});
        auto *msComp = msEditor.findChild<SqlCompletionController *>();
        QVERIFY(msComp != nullptr);
        QSignalSpy msReady(msComp, &SqlCompletionController::ready);
        msEditor.setPlainText(QStringLiteral("SELECT * FROM us"));
        msEditor.moveCursor(QTextCursor::End);
        msComp->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY_WITH_TIMEOUT(!msReady.isEmpty(), 4000);
        const auto msRes = qvariant_cast<EditorCompletionResult>(msReady.last().at(0));
        QVERIFY(std::any_of(msRes.items.cbegin(), msRes.items.cend(), [](const auto &item) {
            return item.label.compare(QLatin1String("users"), Qt::CaseInsensitive) == 0;
        }));

        // Offline exact snapshot loaded from disk must show neutral local-cache hint (never "暂缺" warning).
        quesail::ConnectionProfile offlinePg;
        offlinePg.id = QStringLiteral("pg-offline-cache");
        offlinePg.driver = quesail::DatabaseKind::PostgreSQL;
        offlinePg.database = QStringLiteral("test");
        seed(offlinePg, QStringLiteral("test"), QStringLiteral("public"), QStringLiteral("orders"));
        QVector<quesail::ConnectionProfile> offlineProfiles{offlinePg};
        MetadataController offlineCtrl(service, tabs, offlineProfiles, cachePath, true);
        auto *offlinePane = new QueryPane(offlineProfiles, quesail::WorkspaceTabKind::Query);
        offlinePane->profileId = offlinePg.id;
        offlinePane->database = QStringLiteral("test");
        offlinePane->schema = QStringLiteral("public");
        offlinePane->editor->setDiagnosticContext(offlinePg.driver, QStringLiteral("test"), QStringLiteral("public"));
        tabs.addTab(offlinePane, QStringLiteral("Offline PG"));
        offlineCtrl.updateContext(*offlinePane);
        QTRY_VERIFY_WITH_TIMEOUT(offlinePane->editor->metadataAvailability().completionHint.contains(QStringLiteral("使用本地缓存")), 5000);
        QVERIFY(!offlinePane->editor->metadataAvailability().isAttention);
        QVERIFY(!offlinePane->editor->metadataAvailability().completionHint.contains(QStringLiteral("暂缺")));
    }

    void completionPopupPreservesSecondaryDetailAndShowsObjectComments() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("og-comments-popup");
        profile.driver = quesail::DatabaseKind::OpenGauss;
        profile.database = QStringLiteral("test");

        quesail::MetadataSnapshot snapshot;
        snapshot.profileId = profile.id;
        snapshot.identity = quesail::metadataIdentity(profile);
        snapshot.driver = profile.driver;
        snapshot.database = QStringLiteral("test");
        snapshot.schema = QStringLiteral("public");
        snapshot.key = quesail::metadataKey(profile, snapshot.database, snapshot.schema);
        snapshot.tablesComplete = true;
        snapshot.columnsComplete = true;
        snapshot.routinesComplete = true;
        snapshot.commentsRead = true;
        snapshot.commentsComplete = true;
        snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot.verified = false;

        quesail::MetadataObject orders;
        orders.database = snapshot.database;
        orders.schema = snapshot.schema;
        orders.name = QStringLiteral("orders");
        orders.kind = QStringLiteral("table");
        orders.key = QStringLiteral("table:public:orders");
        orders.columns.push_back({QStringLiteral("order_id"), QStringLiteral("bigint"), QString{}, 1});

        quesail::MetadataObject customers;
        customers.database = snapshot.database;
        customers.schema = snapshot.schema;
        customers.name = QStringLiteral("customers");
        customers.kind = QStringLiteral("table");
        customers.key = QStringLiteral("table:public:customers");
        customers.comments = QStringLiteral("客户主表（复杂对象示例）");
        customers.columns.push_back({QStringLiteral("id"), QStringLiteral("bigint"), QString{}, 1});

        quesail::MetadataObject statsView;
        statsView.database = snapshot.database;
        statsView.schema = snapshot.schema;
        statsView.name = QStringLiteral("v_customer_order_stats");
        statsView.kind = QStringLiteral("view");
        statsView.key = QStringLiteral("view:public:v_customer_order_stats");
        statsView.comments = QStringLiteral("客户订单统计视图");

        quesail::MetadataObject summaryFn;
        summaryFn.database = snapshot.database;
        summaryFn.schema = snapshot.schema;
        summaryFn.name = QStringLiteral("customer_order_summary");
        summaryFn.kind = QStringLiteral("function");
        summaryFn.key = QStringLiteral("function:public:1001");
        summaryFn.minArgs = 1;
        summaryFn.maxArgs = 1;
        summaryFn.comments = QStringLiteral("客户订单汇总，含窗口函数与 CTE");

        snapshot.objects = {orders, customers, statsView, summaryFn};

        // 1. MetadataStore save/load round-trip preserves table/view/function comments.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cachePath = dir.filePath(QStringLiteral("comments.sqlite"));
        quesail::MetadataStore store(cachePath);
        store.replace(snapshot);
        auto loaded = store.load(snapshot.key);
        QVERIFY(loaded != nullptr);
        QCOMPARE(loaded->objects.size(), 4);
        QVERIFY(loaded->commentsRead);
        QVERIFY(loaded->commentsComplete);
        auto findObj = [&](const QString &name) -> const quesail::MetadataObject * {
            for (const auto &obj : loaded->objects) {
                if (obj.name == name) return &obj;
            }
            return nullptr;
        };
        QVERIFY(findObj(QStringLiteral("customers")) != nullptr);
        QCOMPARE(findObj(QStringLiteral("customers"))->comments, QStringLiteral("客户主表（复杂对象示例）"));
        QVERIFY(findObj(QStringLiteral("v_customer_order_stats")) != nullptr);
        QCOMPARE(findObj(QStringLiteral("v_customer_order_stats"))->comments, QStringLiteral("客户订单统计视图"));
        QVERIFY(findObj(QStringLiteral("customer_order_summary")) != nullptr);
        QCOMPARE(findObj(QStringLiteral("customer_order_summary"))->comments, QStringLiteral("客户订单汇总，含窗口函数与 CTE"));

        // 2. supplementGaussJdbcMetadataRelations backfills empty comments without overwriting existing ones.
        {
            quesail::MetadataSnapshot backfilled;
            backfilled.database = QStringLiteral("test");
            quesail::MetadataObject existingEmpty;
            existingEmpty.database = QStringLiteral("test");
            existingEmpty.schema = QStringLiteral("public");
            existingEmpty.name = QStringLiteral("v_customer_order_stats");
            existingEmpty.kind = QStringLiteral("view");
            existingEmpty.key = QStringLiteral("view:public:v_customer_order_stats");
            quesail::MetadataObject existingKeep;
            existingKeep.database = QStringLiteral("test");
            existingKeep.schema = QStringLiteral("public");
            existingKeep.name = QStringLiteral("customers");
            existingKeep.kind = QStringLiteral("table");
            existingKeep.key = QStringLiteral("table:public:customers");
            existingKeep.comments = QStringLiteral("保留已有注释");
            backfilled.objects = {existingEmpty, existingKeep};
            QHash<QPair<QString, QString>, int> relations;
            relations.insert({QStringLiteral("public"), QStringLiteral("v_customer_order_stats")}, 0);
            relations.insert({QStringLiteral("public"), QStringLiteral("customers")}, 1);

            MockDatabase mockDb(QStringLiteral("openGauss 5.0.0"), [](const QString &) {
                quesail::QueryResult res;
                res.rows.push_back({QStringLiteral("public"), QStringLiteral("v_customer_order_stats"),
                                    QStringLiteral("view"), QStringLiteral("补齐的视图注释")});
                res.rows.push_back({QStringLiteral("public"), QStringLiteral("customers"),
                                    QStringLiteral("table"), QStringLiteral("不应覆盖")});
                res.rows.push_back({QStringLiteral("public"), QStringLiteral("orders"),
                                    QStringLiteral("table"), QStringLiteral("新增表注释")});
                return res;
            });
            quesail::jdbc_gauss_detail::supplementGaussJdbcMetadataRelations(
                mockDb, QStringLiteral("public"), backfilled, relations,
                std::make_shared<std::atomic_bool>(false));
            QCOMPARE(backfilled.objects[0].comments, QStringLiteral("补齐的视图注释"));
            QCOMPARE(backfilled.objects[1].comments, QStringLiteral("保留已有注释"));
            QCOMPARE(backfilled.objects.size(), 3);
            QCOMPARE(backfilled.objects[2].comments, QStringLiteral("新增表注释"));
        }

        // 3. SqlEditor completion surfaces localized "缓存" (not raw "cached") and object comments.
        SqlEditor editor;
        editor.setDiagnosticContext(profile.driver, snapshot.database, snapshot.schema);
        editor.setMetadataSnapshot(loaded, {});
        editor.resize(960, 560);
        editor.show();
        editor.setFocus();
        QTRY_VERIFY(editor.hasFocus());
        auto *popup = editor.findChild<SqlCompletionPopup *>();
        QVERIFY(popup != nullptr);
        editor.setPlainText(QStringLiteral("SELECT * FROM "));
        editor.moveCursor(QTextCursor::End);
        editor.showCompletion();
        QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible(), 4000);

        bool sawOrders = false;
        bool sawCustomers = false;
        bool sawView = false;
        bool sawFunction = false;
        for (int row = 0; row < popup->model()->rowCount(); ++row) {
            const auto idx = popup->model()->index(row, 0);
            const QString label = idx.data(Qt::DisplayRole).toString();
            const QString detail = idx.data(CompletionDetailRole).toString();
            const QString comment = idx.data(CompletionCommentRole).toString();
            const QString tooltip = idx.data(Qt::ToolTipRole).toString();
            if (label == QLatin1String("orders")) {
                sawOrders = true;
                QVERIFY(detail.contains(QStringLiteral("缓存")));
                QVERIFY(!detail.contains(QStringLiteral("cached")));
                QVERIFY(tooltip.contains(QStringLiteral("缓存")));
                QVERIFY(!tooltip.contains(QStringLiteral("cached")));
            } else if (label == QLatin1String("customers")) {
                sawCustomers = true;
                QCOMPARE(comment, QStringLiteral("客户主表（复杂对象示例）"));
                QVERIFY(tooltip.contains(QStringLiteral("客户主表（复杂对象示例）")));
                QVERIFY(!tooltip.contains(QStringLiteral("cached")));
            } else if (label == QLatin1String("v_customer_order_stats")) {
                sawView = true;
                QCOMPARE(comment, QStringLiteral("客户订单统计视图"));
                QVERIFY(tooltip.contains(QStringLiteral("客户订单统计视图")));
            } else if (label == QLatin1String("customer_order_summary")) {
                sawFunction = true;
                QCOMPARE(comment, QStringLiteral("客户订单汇总，含窗口函数与 CTE"));
                QVERIFY(detail.contains(QStringLiteral("缓存")));
                QVERIFY(!detail.contains(QStringLiteral("cached")));
                QVERIFY(tooltip.contains(QStringLiteral("客户订单汇总，含窗口函数与 CTE")));
            }
        }
        QVERIFY(sawOrders);
        QVERIFY(sawCustomers);
        QVERIFY(sawView);
        QVERIFY(sawFunction);

        const int prefW = popup->preferredWidth(1000);
        QVERIFY(prefW >= 420);
        QVERIFY(prefW <= 760);
        popup->setMetadataHint(QStringLiteral("使用本地缓存 · 连接后自动校验 test.public"), false);
        popup->resize(prefW, popup->preferredHeight(320));
        QImage img(popup->size(), QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        popup->render(&img);
        QVERIFY(!img.isNull());
    }

    void autonomousMetadataSyncWithoutOpeningConnection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("auto_sync.db"));
        const QString cachePath = dir.filePath(QStringLiteral("auto_sync_cache.sqlite"));
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("auto-sync-sqlite");
        profile.name = QStringLiteral("Auto Sync SQLite");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(profile);
            const auto created = db->execute(
                QStringLiteral("CREATE TABLE orders(id INTEGER PRIMARY KEY, amount REAL);"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        QVector<quesail::ConnectionProfile> profiles{profile};

        quesail::QueryService service;
        QVERIFY(!service.isConnected(profile.id));
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, true);
        int silentCalls = 0;
        controller.setCredentialPreparer([&](quesail::ConnectionProfile &, bool interactive) {
            if (!interactive) ++silentCalls;
            return true;
        });

        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        pane->profileId = profile.id;
        pane->database = dbPath;
        pane->editor->setDiagnosticContext(profile.driver, pane->database, {});
        tabs.addTab(pane, QStringLiteral("Auto Sync"));
        controller.updateContext(*pane);

        QTRY_VERIFY_WITH_TIMEOUT(
            pane->editor->metadataAvailability().state == MetadataAvailabilityState::Ready, 5000);
        QVERIFY(silentCalls >= 1);
        QVERIFY(!service.isConnected(profile.id));
        const auto snap = controller.snapshot(profile, dbPath, {});
        QVERIFY(snap != nullptr);
        const bool hasOrders = std::any_of(snap->objects.cbegin(), snap->objects.cend(),
            [](const quesail::MetadataObject &obj) {
                return obj.name.compare(QLatin1String("orders"), Qt::CaseInsensitive) == 0;
            });
        QVERIFY(hasOrders);
    }

    void needsAuthDefersPassivePromptAndConnectsOnForceRefresh() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("needs_auth.db"));
        const QString cachePath = dir.filePath(QStringLiteral("needs_auth_cache.sqlite"));
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("needs-auth-sqlite");
        profile.name = QStringLiteral("Needs Auth");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(profile);
            const auto created = db->execute(
                QStringLiteral("CREATE TABLE invoices(id INTEGER PRIMARY KEY);"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        QVector<quesail::ConnectionProfile> profiles{profile};

        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, true);
        int interactiveCalls = 0;
        bool unlocked = false;
        controller.setCredentialPreparer([&](quesail::ConnectionProfile &, bool interactive) {
            if (!interactive) return unlocked;
            ++interactiveCalls;
            unlocked = true;
            return true;
        });

        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        pane->profileId = profile.id;
        pane->database = dbPath;
        pane->editor->setDiagnosticContext(profile.driver, pane->database, {});
        tabs.addTab(pane, QStringLiteral("Auth Gate"));
        controller.updateContext(*pane);
        QTest::qWait(250);

        QCOMPARE(interactiveCalls, 0);
        QVERIFY(pane->editor->metadataAvailability().canForceRefresh);
        QVERIFY(controller.forceRefreshCurrent());
        QTRY_VERIFY_WITH_TIMEOUT(
            pane->editor->metadataAvailability().state == MetadataAvailabilityState::Ready, 5000);
        QCOMPARE(interactiveCalls, 1);
    }

    void manualDisconnectPausesSilentSyncUntilExplicitAction() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("manual_disc.db"));
        const QString cachePath = dir.filePath(QStringLiteral("manual_disc_cache.sqlite"));
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("manual-disc-sqlite");
        profile.name = QStringLiteral("Manual Disc");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(profile);
            const auto created = db->execute(
                QStringLiteral("CREATE TABLE products(id INTEGER PRIMARY KEY);"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        QVector<quesail::ConnectionProfile> profiles{profile};

        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, true);
        int silentCalls = 0;
        controller.setCredentialPreparer([&](quesail::ConnectionProfile &, bool interactive) {
            if (!interactive) ++silentCalls;
            return true;
        });

        controller.markManuallyDisconnected(profile.id);
        QVERIFY(controller.isManuallyDisconnected(profile.id));

        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query);
        pane->profileId = profile.id;
        pane->database = dbPath;
        pane->editor->setDiagnosticContext(profile.driver, pane->database, {});
        tabs.addTab(pane, QStringLiteral("Manual Disc"));
        controller.updateContext(*pane);
        QTest::qWait(250);

        QCOMPARE(silentCalls, 0);
        QVERIFY(pane->editor->metadataAvailability().canForceRefresh);
        QVERIFY(controller.forceRefreshCurrent());
        QVERIFY(!controller.isManuallyDisconnected(profile.id));
        QTRY_VERIFY_WITH_TIMEOUT(
            pane->editor->metadataAvailability().state == MetadataAvailabilityState::Ready, 5000);
    }

    void sourceDefinitionPoolsSessionAndMarksConnected() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("source_pool.db"));
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("source-pool-sqlite");
        profile.name = QStringLiteral("Source Pool");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(profile);
            const auto created = db->execute(
                QStringLiteral("CREATE VIEW v_orders AS SELECT 1 AS id;"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        quesail::CatalogNode node;
        node.kind = QStringLiteral("view");
        node.database = dbPath;
        node.name = QStringLiteral("v_orders");
        node.object = QStringLiteral("v_orders");

        quesail::QueryService service;
        QVERIFY(!service.isConnected(profile.id));
        int stateChanges = 0;
        QObject::connect(&service, &quesail::QueryService::connectionStatesChanged,
                         [&] { ++stateChanges; });
        bool done = false;
        quesail::SourceDesignResult got;
        QObject::connect(&service, &quesail::QueryService::sourceDesignCompleted,
                         [&](const QString &id, const quesail::SourceDesignResult &result) {
                             if (id == QLatin1String("src-pool-req")) {
                                 got = result;
                                 done = true;
                             }
                         });
        QVERIFY(service.sourceDefinition(profile, node, QStringLiteral("src-pool-req")));
        QTRY_VERIFY_WITH_TIMEOUT(done, 5000);
        QVERIFY2(got.error.isEmpty(), qPrintable(got.error));
        QVERIFY(got.definition.sql.contains(QLatin1String("v_orders"), Qt::CaseInsensitive));
        QVERIFY(service.isConnected(profile.id));
        QVERIFY(stateChanges >= 1);
    }

    void forceRefreshScopeSyncsWithoutOpenTabs() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("scope_sync.db"));
        const QString cachePath = dir.filePath(QStringLiteral("scope_sync_cache.sqlite"));
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("scope-sync-sqlite");
        profile.name = QStringLiteral("Scope Sync");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(profile);
            const auto created = db->execute(
                QStringLiteral("CREATE TABLE shipments(id INTEGER PRIMARY KEY);"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        QVector<quesail::ConnectionProfile> profiles{profile};
        quesail::QueryService service;
        QTabWidget tabs;
        MetadataController controller(service, tabs, profiles, cachePath, true);
        QVERIFY(controller.forceRefreshScope(profile.id, dbPath, {}));
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            const auto snap = controller.snapshot(profile, dbPath, {});
            return snap && snap->usable() && std::any_of(snap->objects.cbegin(), snap->objects.cend(),
                [](const quesail::MetadataObject &o) { return o.name.compare(QLatin1String("shipments"), Qt::CaseInsensitive) == 0; });
        }(), 5000);
    }

    void objectDetailsPoolsSessionAndMarksConnected() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("details_pool.db"));
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("details-pool-sqlite");
        profile.name = QStringLiteral("Details Pool");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(profile);
            const auto created = db->execute(
                QStringLiteral("CREATE TABLE audit_log(id INTEGER PRIMARY KEY);"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        quesail::CatalogNode node;
        node.kind = QStringLiteral("table"); node.database = dbPath; node.name = node.object = QStringLiteral("audit_log");
        quesail::QueryService service;
        QVERIFY(!service.isConnected(profile.id));
        bool done = false; quesail::CatalogObjectDetails details;
        QObject::connect(&service, &quesail::QueryService::objectDetailsCompleted,
                         [&](const QString &id, const quesail::CatalogObjectDetails &d) {
                             if (id == QLatin1String("details-pool-req")) { details = d; done = true; }
                         });
        QVERIFY(service.objectDetails(profile, node, QStringLiteral("details-pool-req")));
        QTRY_VERIFY_WITH_TIMEOUT(done, 5000);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QVERIFY(service.isConnected(profile.id));
    }

    void idleSessionReapReleasesIdleButKeepsActiveTransaction() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("idle_reap.db"));
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("idle-reap-sqlite");
        profile.name = QStringLiteral("Idle Reap");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        {
            QFile initFile(dbPath);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
            auto db = quesail::connectDatabase(profile);
            const auto created = db->execute(
                QStringLiteral("CREATE VIEW v_idle AS SELECT 1 AS id;"),
                {}, std::make_shared<std::atomic_bool>(false));
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        }
        quesail::CatalogNode node;
        node.kind = QStringLiteral("view"); node.database = dbPath; node.name = node.object = QStringLiteral("v_idle");
        quesail::QueryService service;
        QStringList reapedIds;
        QObject::connect(&service, &quesail::QueryService::idleSessionsReaped,
                         [&](const QStringList &ids) { reapedIds << ids; });
        bool srcDone = false;
        QObject::connect(&service, &quesail::QueryService::sourceDesignCompleted,
                         [&](const QString &id, const quesail::SourceDesignResult &) {
                             if (id == QLatin1String("idle-open")) srcDone = true;
                         });
        QVERIFY(service.sourceDefinition(profile, node, QStringLiteral("idle-open")));
        QTRY_VERIFY_WITH_TIMEOUT(srcDone, 5000);
        QVERIFY(service.isConnected(profile.id));
        service.reapIdleSessions(0);
        QTRY_VERIFY_WITH_TIMEOUT(!service.isConnected(profile.id), 5000);
        QVERIFY(reapedIds.contains(profile.id));

        bool txDone = false;
        QObject::connect(&service, &quesail::QueryService::completed,
                         [&](const quesail::QueryOutcome &) { txDone = true; });
        quesail::QueryExecutionOptions txOpts; txOpts.autoCommit = false;
        QVERIFY(service.run(profile, QStringLiteral("BEGIN;"), {}, txOpts));
        QTRY_VERIFY_WITH_TIMEOUT(txDone, 5000);
        QVERIFY(service.isConnected(profile.id));
        service.reapIdleSessions(0);
        QTest::qWait(150);
        QVERIFY(service.isConnected(profile.id));
    }
};

QTEST_MAIN(SystemMetadataCacheTest)
#include "system_metadata_cache_test.moc"
