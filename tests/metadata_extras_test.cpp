// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "extended_metadata_extras.hpp"
#include "jdbc_catalog_gauss.hpp"
#include "jdbc_metadata_extras.hpp"
#include "metadata_collect_extras.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/compiler.hpp"

#include <QDateTime>
#include <QTemporaryDir>
#include <QtTest>
#include <cstdint>
#include <functional>

using namespace quesail;

namespace {
struct MockCatalogDb final : Database {
    std::function<QueryResult(const QString &)> handler;
    QStringList queries;
    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        queries.append(sql);
        return handler ? handler(sql) : QueryResult{};
    }
    QueryResult executeBound(const QString &sql, const QVector<QVariant> &, QueryLimits limits,
                             const Cancellation &cancel) override {
        return execute(sql, limits, cancel);
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("openGauss 5.0.0"); }
};
} // namespace

class MetadataExtrasTest final : public QObject {
    Q_OBJECT

private slots:
    void scopedPostgresExtrasCollectsAllObjectsAndResolvesInCompiler() {
        MockCatalogDb db;
        db.handler = [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("c.relkind IN ('S','L')"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("seq_order_id"), QStringLiteral("order seq"), QStringLiteral("101")});
            } else if (sql.contains(QStringLiteral("datallowconn"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("test"), QStringLiteral("102")});
            } else if (sql.contains(QStringLiteral("c.relkind IN ('i','I')"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("idx_orders_cust"), QStringLiteral("orders"), QStringLiteral("103")});
            } else if (sql.contains(QStringLiteral("tgisinternal"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("trg_audit_orders"), QStringLiteral("orders"), QStringLiteral("104")});
            } else if (sql.contains(QStringLiteral("t.typtype IN ('d','e','r')"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("address_type"), QStringLiteral("c"), QStringLiteral("201"), QStringLiteral("301")});
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("order_status"), QStringLiteral("e"), QStringLiteral("202"), QStringLiteral("0")});
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("positive_amount"), QStringLiteral("d"), QStringLiteral("203"), QStringLiteral("0")});
            } else if (sql.contains(QStringLiteral("a.attrelid::text"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("301"), 1, QStringLiteral("city"), QStringLiteral("text")});
                r.rows.append(QVector<QVariant>{QStringLiteral("301"), 2, QStringLiteral("zip"), QStringLiteral("text")});
            } else if (sql.contains(QStringLiteral("e.enumtypid::text"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("202"), QStringLiteral("pending")});
                r.rows.append(QVector<QVariant>{QStringLiteral("202"), QStringLiteral("paid")});
            } else if (sql.contains(QStringLiteral("pg_synonym"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("syn_orders"), QStringLiteral("{public}"), QStringLiteral("orders"), QStringLiteral("401")});
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("syn_remote"), QStringLiteral("other_schema"), QStringLiteral("remote_tbl"), QStringLiteral("402")});
            } else if (sql.contains(QStringLiteral("FROM pg_catalog.gs_package k"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("pkg_billing"), QStringLiteral("501")});
            } else if (sql.contains(QStringLiteral("p.propackageid<>0"))) {
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("calc_total"), QStringLiteral("f"), QStringLiteral("601"), 1, 0, 0, QStringLiteral("pkg_billing"), QStringLiteral("numeric")});
            }
            return r;
        };

        MetadataSnapshot snap;
        snap.driver = DatabaseKind::OpenGauss;
        snap.database = QStringLiteral("test");
        snap.schema = QStringLiteral("public");
        snap.searchPath = QStringList{QStringLiteral("public")};
        snap.tablesComplete = true;
        snap.columnsComplete = true;
        snap.routinesComplete = true;
        snap.verified = true;
        snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();

        MetadataObject orders;
        orders.database = QStringLiteral("test");
        orders.schema = QStringLiteral("public");
        orders.name = QStringLiteral("orders");
        orders.kind = QStringLiteral("table");
        orders.key = metadataObjectFingerprint(orders.kind, orders.schema, orders.name);
        orders.columns.push_back(MetadataColumn{QStringLiteral("order_id"), QStringLiteral("bigint"), {}, 1});
        snap.objects.push_back(std::move(orders));

        jdbc_gauss_detail::ScopedPostgresCatalogMeta meta;
        meta.classTable = QStringLiteral("pg_catalog.pg_class");
        meta.namespaceTable = QStringLiteral("pg_catalog.pg_namespace");
        meta.indexTable = QStringLiteral("pg_catalog.pg_index");
        meta.triggerTable = QStringLiteral("pg_catalog.pg_trigger");
        meta.typeTable = QStringLiteral("pg_catalog.pg_type");
        meta.attributeTable = QStringLiteral("pg_catalog.pg_attribute");
        meta.enumTable = QStringLiteral("pg_catalog.pg_enum");
        meta.databaseTable = QStringLiteral("pg_catalog.pg_database");
        meta.procTable = QStringLiteral("pg_catalog.pg_proc");
        meta.objDescBuiltin = QStringLiteral("pg_catalog.obj_description");
        meta.formatTypeBuiltin = QStringLiteral("pg_catalog.format_type");
        meta.hasDbPrivBuiltin = QStringLiteral("pg_catalog.has_database_privilege");
        meta.sysSchema = QStringLiteral("pg_catalog");

        jdbc_gauss_detail::supplementScopedPostgresMetadataExtras(
            db, DatabaseKind::OpenGauss, meta, snap, cancellation());

        auto countKind = [&](const QString &kind) {
            int n = 0;
            for (const auto &o : snap.objects)
                if (o.kind == kind) ++n;
            return n;
        };
        QCOMPARE(countKind(QStringLiteral("sequence")), 1);
        QCOMPARE(countKind(QStringLiteral("database")), 1);
        QCOMPARE(countKind(QStringLiteral("index")), 1);
        QCOMPARE(countKind(QStringLiteral("trigger")), 1);
        QCOMPARE(countKind(QStringLiteral("type")), 3);
        QCOMPARE(countKind(QStringLiteral("synonym")), 2);
        QCOMPARE(countKind(QStringLiteral("package")), 1);
        QCOMPARE(countKind(QStringLiteral("package_function")), 1);

        auto snapPtr = std::make_shared<MetadataSnapshot>(std::move(snap));
        MetadataCatalog catalog(snapPtr);
        sql::compiler::NameResolutionContext ctx;
        ctx.dialect = sql::compiler::Dialect::PostgreSQL;
        ctx.database = "test";
        ctx.schema = "public";
        ctx.postgresSearchPath = std::make_shared<std::vector<sql::compiler::PgSearchPathEntry>>(
            std::vector<sql::compiler::PgSearchPathEntry>{{"public", false}});

        // Custom types & shapes
        const auto composite = catalog.findPostgresType(ctx, {"public", "address_type"});
        QVERIFY(composite && composite->postgresType && composite->postgresType->composite);
        QCOMPARE(composite->postgresType->composite->columns.size(), std::size_t(2));

        const auto enumType = catalog.findPostgresType(ctx, {"public", "order_status"});
        QVERIFY(enumType && enumType->postgresType && enumType->postgresType->enumeration);
        QCOMPARE(enumType->postgresType->enumValues.size(), std::size_t(2));

        const auto domainType = catalog.findPostgresType(ctx, {"public", "positive_amount"});
        QVERIFY(domainType.has_value());

        // Packaged routine lookup
        const auto pkgFn1 = catalog.findRoutines(ctx, {"pkg_billing", "calc_total"}, false);
        QCOMPARE(pkgFn1.size(), std::size_t(1));
        const auto pkgFn2 = catalog.findRoutines(ctx, {"public", "pkg_billing", "calc_total"}, false);
        QCOMPARE(pkgFn2.size(), std::size_t(1));

        // Synonym resolves through to public.orders (validates target columns!)
        sql::compiler::LanguageOptions opts;
        opts.extension = sql::compiler::SqlExtension::OpenGauss;
        const auto synOk = sql::compiler::compile(
            sql::compiler::Dialect::PostgreSQL,
            "SELECT order_id FROM public.syn_orders;", opts, &catalog, ctx);
        QVERIFY2(synOk->diagnostics.empty(),
                 synOk->diagnostics.empty() ? "" : synOk->diagnostics.front().message.c_str());

        const auto synBadCol = sql::compiler::compile(
            sql::compiler::Dialect::PostgreSQL,
            "SELECT nonexistent_col FROM public.syn_orders;", opts, &catalog, ctx);
        QVERIFY(!synBadCol->diagnostics.empty());
        QCOMPARE(synBadCol->diagnostics.front().code, sql::compiler::DiagnosticCode::UnknownColumn);

        // Unloaded target synonym produces no false UnknownTable
        const auto synUnloaded = sql::compiler::compile(
            sql::compiler::Dialect::PostgreSQL,
            "SELECT * FROM public.syn_remote;", opts, &catalog, ctx);
        QVERIFY2(synUnloaded->diagnostics.empty(),
                 synUnloaded->diagnostics.empty() ? "" : synUnloaded->diagnostics.front().message.c_str());
    }

    void genericJdbcExtrasCoversDb2HanaH2HsqldbDerbyInformixFirebird() {
        const auto runFor = [](DatabaseKind kind, const QString &scope,
                               std::function<QueryResult(const QString &)> handler) {
            MockCatalogDb db;
            db.handler = std::move(handler);
            ConnectionProfile p;
            p.driver = kind;
            MetadataSnapshot snap;
            snap.driver = kind;
            snap.database = QStringLiteral("SAMPLE");
            snap.schema = scope;
            snap.tablesComplete = true;
            snap.columnsComplete = true;
            snap.verified = true;
            snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            jdbc_extras_detail::supplementGenericJdbcMetadataExtras(db, p, scope, snap, cancellation());
            return snap;
        };

        // DB2
        const auto db2 = runFor(DatabaseKind::Db2, QStringLiteral("APP"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("SYSCAT.SEQUENCES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("SEQ_1"), QStringLiteral("seq")});
            else if (sql.contains(QStringLiteral("SYSCAT.INDEXES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("IDX_1"), QStringLiteral("ORDERS"), QStringLiteral("")});
            else if (sql.contains(QStringLiteral("SYSCAT.TRIGGERS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("TRG_1"), QStringLiteral("ORDERS"), QStringLiteral("")});
            else if (sql.contains(QStringLiteral("TYPE='A'")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("ALIAS_ORDERS"), QStringLiteral("APP"), QStringLiteral("ORDERS"), QStringLiteral("")});
            return r;
        });
        QCOMPARE(db2.objects.size(), 4);
        MetadataCatalog db2Cat(std::make_shared<MetadataSnapshot>(db2));
        sql::compiler::NameResolutionContext db2Ctx;
        db2Ctx.database = "SAMPLE";
        db2Ctx.schema = "APP";
        const auto db2Alias = sql::compiler::compile(
            sql::compiler::Dialect::Db2, "SELECT * FROM APP.ALIAS_ORDERS;", {}, &db2Cat, db2Ctx);
        QVERIFY2(db2Alias->diagnostics.empty(),
                 db2Alias->diagnostics.empty() ? "" : db2Alias->diagnostics.front().message.c_str());

        // SAP HANA
        const auto hana = runFor(DatabaseKind::SapHana, QStringLiteral("APP"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("SYS.SEQUENCES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("S1")});
            else if (sql.contains(QStringLiteral("SYS.INDEXES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("I1"), QStringLiteral("T1")});
            else if (sql.contains(QStringLiteral("SYS.TRIGGERS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("TR1"), QStringLiteral("T1")});
            else if (sql.contains(QStringLiteral("SYS.SYNONYMS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("SY1"), QStringLiteral("APP"), QStringLiteral("T1")});
            return r;
        });
        QCOMPARE(hana.objects.size(), 4);

        // H2
        const auto h2 = runFor(DatabaseKind::H2, QStringLiteral("PUBLIC"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("SEQUENCES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("PUBLIC"), QStringLiteral("S1")});
            else if (sql.contains(QStringLiteral("INDEXES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("PUBLIC"), QStringLiteral("I1"), QStringLiteral("T1")});
            else if (sql.contains(QStringLiteral("TRIGGERS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("PUBLIC"), QStringLiteral("TR1"), QStringLiteral("T1")});
            return r;
        });
        QCOMPARE(h2.objects.size(), 3);

        // HSQLDB
        const auto hsql = runFor(DatabaseKind::HsqlDb, QStringLiteral("PUBLIC"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("SEQUENCES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("PUBLIC"), QStringLiteral("S1")});
            else if (sql.contains(QStringLiteral("TRIGGERS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("PUBLIC"), QStringLiteral("TR1"), QStringLiteral("T1")});
            return r;
        });
        QCOMPARE(hsql.objects.size(), 2);

        // Derby
        const auto derby = runFor(DatabaseKind::Derby, QStringLiteral("APP"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("SYSSEQUENCES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("S1")});
            else if (sql.contains(QStringLiteral("SYSTRIGGERS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("TR1"), QStringLiteral("T1")});
            return r;
        });
        QCOMPARE(derby.objects.size(), 2);

        // Informix
        const auto ifx = runFor(DatabaseKind::Informix, QStringLiteral("informix"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("tabtype='Q'")))
                r.rows.append(QVector<QVariant>{QStringLiteral("informix"), QStringLiteral("s1")});
            else if (sql.contains(QStringLiteral("syssyntable")))
                r.rows.append(QVector<QVariant>{QStringLiteral("informix"), QStringLiteral("syn1"), QStringLiteral("informix"), QStringLiteral("t1"), 0});
            else if (sql.contains(QStringLiteral("systriggers")))
                r.rows.append(QVector<QVariant>{QStringLiteral("informix"), QStringLiteral("tr1"), QStringLiteral("t1")});
            return r;
        });
        QCOMPARE(ifx.objects.size(), 3);
        QVERIFY(ifx.objects[1].oracleSynonym.has_value());
        QCOMPARE(ifx.objects[1].oracleSynonym->name, QStringLiteral("t1"));

        // Firebird JDBC
        const auto fb = runFor(DatabaseKind::Firebird, {}, [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("RDB$GENERATORS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("GEN_1")});
            else if (sql.contains(QStringLiteral("RDB$INDICES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("IDX_1"), QStringLiteral("TBL_1")});
            else if (sql.contains(QStringLiteral("RDB$TRIGGERS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("TRG_1"), QStringLiteral("TBL_1")});
            return r;
        });
        QCOMPARE(fb.objects.size(), 3);

        // Graceful handling on query failure
        const auto errSnap = runFor(DatabaseKind::Db2, QStringLiteral("APP"), [](const QString &) {
            QueryResult r;
            r.error = QStringLiteral("SQL0551N permission denied");
            return r;
        });
        QVERIFY(errSnap.objects.isEmpty());
    }

    void metadataStorePersistsNonOracleSynonymTargets() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MetadataStore store(dir.filePath(QStringLiteral("meta.db")));

        for (DatabaseKind kind : {DatabaseKind::OpenGauss, DatabaseKind::Dameng}) {
            MetadataSnapshot snap;
            snap.key = QStringLiteral("scope-%1").arg(int(kind));
            snap.profileId = QStringLiteral("p1");
            snap.identity = QStringLiteral("id1");
            snap.database = QStringLiteral("test");
            snap.schema = QStringLiteral("public");
            snap.driver = kind;
            snap.tablesComplete = true;
            snap.columnsComplete = true;
            snap.verified = true;
            snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();

            MetadataObject syn;
            syn.database = QStringLiteral("test");
            syn.schema = QStringLiteral("public");
            syn.name = QStringLiteral("syn_orders");
            syn.kind = QStringLiteral("synonym");
            syn.key = metadataObjectFingerprint(syn.kind, syn.schema, syn.name);
            syn.oracleSynonym = MetadataOracleSynonym{QStringLiteral("sales"), QStringLiteral("orders"), true};
            snap.objects.push_back(std::move(syn));

            store.replace(snap);
            const auto loaded = store.load(snap.key);
            QVERIFY(loaded != nullptr);
            QCOMPARE(loaded->objects.size(), 1);
            QVERIFY(loaded->objects.first().oracleSynonym.has_value());
            QCOMPARE(loaded->objects.first().oracleSynonym->schema, QStringLiteral("sales"));
            QCOMPARE(loaded->objects.first().oracleSynonym->name, QStringLiteral("orders"));
            QCOMPARE(loaded->objects.first().oracleSynonym->remote, true);
        }
    }

    void metadataStorePersistsForeignKeysGaussModeAndPgTriggerRole() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MetadataStore store(dir.filePath(QStringLiteral("meta_fk.db")));

        MetadataSnapshot snap;
        snap.key = QStringLiteral("gauss-fk-scope");
        snap.profileId = QStringLiteral("p-gauss");
        snap.identity = QStringLiteral("id-gauss");
        snap.database = QStringLiteral("test");
        snap.schema = QStringLiteral("public");
        snap.driver = DatabaseKind::GaussDb;
        snap.openGaussMode = sql::compiler::OpenGaussMode::MySql;
        snap.tablesComplete = true;
        snap.columnsComplete = true;
        snap.routinesComplete = true;
        snap.verified = true;
        snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();

        MetadataObject tbl;
        tbl.database = QStringLiteral("test");
        tbl.schema = QStringLiteral("public");
        tbl.name = QStringLiteral("orders");
        tbl.kind = QStringLiteral("table");
        tbl.key = metadataObjectFingerprint(tbl.kind, tbl.schema, tbl.name);
        tbl.foreignKeys.push_back(MetadataForeignKey{
            QStringLiteral("fk_orders_cust"),
            QStringList{QStringLiteral("tenant_id"), QStringLiteral("customer_id")},
            QStringLiteral("test"),
            QStringLiteral("public"),
            QStringLiteral("customers"),
            QStringList{QStringLiteral("tenant_id"), QStringLiteral("id")}});
        tbl.foreignKeys.push_back(MetadataForeignKey{
            QStringLiteral("fk_orders_prod"),
            QStringList{QStringLiteral("product_id")},
            QStringLiteral("test"),
            QStringLiteral("public"),
            QStringLiteral("products"),
            QStringList{QStringLiteral("id")}});
        snap.objects.push_back(std::move(tbl));

        MetadataObject trigFn;
        trigFn.database = QStringLiteral("test");
        trigFn.schema = QStringLiteral("public");
        trigFn.name = QStringLiteral("audit_orders_fn");
        trigFn.kind = QStringLiteral("function");
        trigFn.type = QStringLiteral("trigger");
        trigFn.key = metadataObjectFingerprint(trigFn.kind, trigFn.schema, QStringLiteral("9001"));
        snap.objects.push_back(std::move(trigFn));

        store.replace(snap);
        const auto loaded = store.load(snap.key);
        QVERIFY(loaded != nullptr);
        QVERIFY(loaded->openGaussMode.has_value());
        QCOMPARE(*loaded->openGaussMode, sql::compiler::OpenGaussMode::MySql);

        const MetadataObject *loadedTbl = nullptr;
        const MetadataObject *loadedFn = nullptr;
        for (const auto &o : loaded->objects) {
            if (o.kind == QLatin1String("table")) loadedTbl = &o;
            if (o.kind == QLatin1String("function")) loadedFn = &o;
        }
        QVERIFY(loadedTbl != nullptr);
        QCOMPARE(loadedTbl->foreignKeys.size(), 2);
        QCOMPARE(loadedTbl->foreignKeys[0].name, QStringLiteral("fk_orders_cust"));
        QCOMPARE(loadedTbl->foreignKeys[0].columns.size(), 2);
        QCOMPARE(loadedTbl->foreignKeys[0].refTable, QStringLiteral("customers"));
        QCOMPARE(loadedTbl->foreignKeys[1].refTable, QStringLiteral("products"));
        QVERIFY(loadedFn != nullptr);
        QCOMPARE(loadedFn->routineKind, sql::compiler::RoutineKind::TriggerFunction);
    }

    void extendedMetadataExtrasCoversCockroachFirebirdDuckDbClickHouseDoris() {
        const auto runFor = [](DatabaseKind kind, const QString &scope,
                               std::function<QueryResult(const QString &)> handler) {
            MockCatalogDb db;
            db.handler = std::move(handler);
            ConnectionProfile p;
            p.driver = kind;
            MetadataSnapshot snap;
            snap.driver = kind;
            snap.database = QStringLiteral("db");
            snap.schema = scope;
            snap.searchPath = QStringList{scope};
            snap.tablesComplete = true;
            snap.columnsComplete = true;
            snap.verified = true;
            snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            extended_extras_detail::supplementExtendedMetadataExtras(db, p, scope, snap, cancellation());
            return snap;
        };

        // CockroachDB sequence + compile check
        const auto crdb = runFor(DatabaseKind::CockroachDb, QStringLiteral("public"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("c.relkind='S'")))
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("seq_id"), QStringLiteral("11")});
            else if (sql.contains(QStringLiteral("c.relkind IN ('i','I')")))
                r.rows.append(QVector<QVariant>{QStringLiteral("public"), QStringLiteral("idx_a"), QStringLiteral("orders"), QStringLiteral("12")});
            else if (sql.contains(QStringLiteral("datallowconn")))
                r.rows.append(QVector<QVariant>{QStringLiteral("defaultdb"), QStringLiteral("13")});
            return r;
        });
        QCOMPARE(crdb.objects.size(), 3);
        MetadataCatalog crdbCat(std::make_shared<MetadataSnapshot>(crdb));
        sql::compiler::NameResolutionContext crdbCtx;
        crdbCtx.database = "db";
        crdbCtx.schema = "public";
        const auto crdbSeq = sql::compiler::compile(
            sql::compiler::Dialect::PostgreSQL, "SELECT last_value, is_called FROM public.seq_id;", {}, &crdbCat, crdbCtx);
        QVERIFY2(crdbSeq->diagnostics.empty(),
                 crdbSeq->diagnostics.empty() ? "" : crdbSeq->diagnostics.front().message.c_str());

        // Firebird native
        const auto fb = runFor(DatabaseKind::Firebird, {}, [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("RDB$GENERATORS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("GEN_1")});
            else if (sql.contains(QStringLiteral("RDB$INDICES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("IDX_1"), QStringLiteral("T1")});
            else if (sql.contains(QStringLiteral("RDB$TRIGGERS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("TRG_1"), QStringLiteral("T1")});
            else if (sql.contains(QStringLiteral("RDB$FIELDS")))
                r.rows.append(QVector<QVariant>{QStringLiteral("DOM_AMT")});
            else if (sql.contains(QStringLiteral("RDB$PACKAGES")))
                r.rows.append(QVector<QVariant>{QStringLiteral("PKG_1")});
            return r;
        });
        QCOMPARE(fb.objects.size(), 5);

        // DuckDB
        const auto duck = runFor(DatabaseKind::DuckDb, QStringLiteral("main"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("duckdb_sequences")))
                r.rows.append(QVector<QVariant>{QStringLiteral("main"), QStringLiteral("seq_1")});
            else if (sql.contains(QStringLiteral("duckdb_indexes")))
                r.rows.append(QVector<QVariant>{QStringLiteral("main"), QStringLiteral("idx_1"), QStringLiteral("t1")});
            else if (sql.contains(QStringLiteral("duckdb_types")))
                r.rows.append(QVector<QVariant>{QStringLiteral("main"), QStringLiteral("mood")});
            else if (sql.contains(QStringLiteral("duckdb_functions")))
                r.rows.append(QVector<QVariant>{QStringLiteral("main"), QStringLiteral("add_one"), QStringLiteral("macro")});
            return r;
        });
        QCOMPARE(duck.objects.size(), 4);

        // ClickHouse dictionary queryable without UnknownTable/UnknownColumn
        const auto ch = runFor(DatabaseKind::ClickHouse, QStringLiteral("default"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("system.databases")))
                r.rows.append(QVector<QVariant>{QStringLiteral("default")});
            else if (sql.contains(QStringLiteral("system.dictionaries")))
                r.rows.append(QVector<QVariant>{QStringLiteral("dict_users"), QStringLiteral("user dict")});
            else if (sql.contains(QStringLiteral("system.functions")))
                r.rows.append(QVector<QVariant>{QStringLiteral("my_udf")});
            return r;
        });
        QCOMPARE(ch.objects.size(), 3);
        MetadataCatalog chCat(std::make_shared<MetadataSnapshot>(ch));
        sql::compiler::NameResolutionContext chCtx;
        chCtx.database = "db";
        chCtx.schema = "default";
        sql::compiler::LanguageOptions chOpts;
        chOpts.extension = sql::compiler::SqlExtension::ClickHouse;
        const auto chDict = sql::compiler::compile(
            sql::compiler::Dialect::MySQL, "SELECT id, name FROM dict_users;", chOpts, &chCat, chCtx);
        QVERIFY2(chDict->diagnostics.empty(),
                 chDict->diagnostics.empty() ? "" : chDict->diagnostics.front().message.c_str());

        // Doris (analytical MySQL)
        const auto doris = runFor(DatabaseKind::Doris, QStringLiteral("analytics"), [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("information_schema.schemata")))
                r.rows.append(QVector<QVariant>{QStringLiteral("analytics")});
            else if (sql.contains(QStringLiteral("information_schema.statistics")))
                r.rows.append(QVector<QVariant>{QStringLiteral("analytics"), QStringLiteral("idx_u"), QStringLiteral("users")});
            return r;
        });
        QCOMPARE(doris.objects.size(), 2);
    }

    void clusterAndDdlObjectsMappedInMetadataCatalog() {
        const auto runNative = [](DatabaseKind kind, std::function<QueryResult(const QString &)> handler) {
            MockCatalogDb db;
            db.handler = std::move(handler);
            ConnectionProfile p;
            p.driver = kind;
            MetadataSnapshot snap;
            snap.driver = kind;
            snap.database = QStringLiteral("test");
            snap.schema = QStringLiteral("public");
            snap.verified = true;
            snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            metadata_extras_detail::supplementClusterAndDdlObjects(db, p, snap, cancellation());
            return snap;
        };

        using K = sql::compiler::CatalogObjectKind;
        sql::compiler::NameResolutionContext ctx;
        ctx.database = "test";

        // PostgreSQL pub/sub/tablespace/role
        const auto pg = runNative(DatabaseKind::PostgreSQL, [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("pg_publication"))) r.rows.append(QVector<QVariant>{QStringLiteral("pub_1"), QStringLiteral("1")});
            else if (sql.contains(QStringLiteral("pg_subscription"))) r.rows.append(QVector<QVariant>{QStringLiteral("sub_1"), QStringLiteral("2")});
            else if (sql.contains(QStringLiteral("pg_tablespace"))) r.rows.append(QVector<QVariant>{QStringLiteral("pg_default"), QStringLiteral("3")});
            else if (sql.contains(QStringLiteral("pg_roles"))) r.rows.append(QVector<QVariant>{QStringLiteral("app_role"), QStringLiteral("4")});
            return r;
        });
        MetadataCatalog pgCat(std::make_shared<MetadataSnapshot>(pg));
        QCOMPARE(pgCat.listObjects(ctx, K::Publication, 10).size(), std::size_t(1));
        QCOMPARE(pgCat.listObjects(ctx, K::Subscription, 10).size(), std::size_t(1));
        QCOMPARE(pgCat.listObjects(ctx, K::Tablespace, 10).size(), std::size_t(1));
        QCOMPARE(pgCat.listObjects(ctx, K::Role, 10).size(), std::size_t(1));

        // MySQL tablespace + account
        const auto my = runNative(DatabaseKind::MySQL, [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("information_schema.files"))) r.rows.append(QVector<QVariant>{QStringLiteral("ts_1")});
            else if (sql.contains(QStringLiteral("mysql.user"))) r.rows.append(QVector<QVariant>{QStringLiteral("'app'@'%'")});
            return r;
        });
        MetadataCatalog myCat(std::make_shared<MetadataSnapshot>(my));
        QCOMPARE(myCat.listObjects(ctx, K::Tablespace, 10).size(), std::size_t(1));
        QCOMPARE(myCat.listObjects(ctx, K::MySqlAccount, 10).size(), std::size_t(1));

        // SQL Server role + partition function/scheme
        const auto ss = runNative(DatabaseKind::SQLServer, [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("database_principals"))) r.rows.append(QVector<QVariant>{QStringLiteral("db_reader")});
            else if (sql.contains(QStringLiteral("partition_functions"))) r.rows.append(QVector<QVariant>{QStringLiteral("pf_date")});
            else if (sql.contains(QStringLiteral("partition_schemes"))) r.rows.append(QVector<QVariant>{QStringLiteral("ps_date")});
            return r;
        });
        MetadataCatalog ssCat(std::make_shared<MetadataSnapshot>(ss));
        QCOMPARE(ssCat.listObjects(ctx, K::Role, 10).size(), std::size_t(1));
        QCOMPARE(ssCat.listObjects(ctx, K::PartitionFunction, 10).size(), std::size_t(1));
        QCOMPARE(ssCat.listObjects(ctx, K::PartitionScheme, 10).size(), std::size_t(1));

        // DB2 tablespace + role
        MockCatalogDb db2Db;
        db2Db.handler = [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("SYSCAT.TABLESPACES"))) r.rows.append(QVector<QVariant>{QStringLiteral("USERSPACE1")});
            else if (sql.contains(QStringLiteral("SYSCAT.ROLES"))) r.rows.append(QVector<QVariant>{QStringLiteral("ANALYST")});
            return r;
        };
        ConnectionProfile db2Prof;
        db2Prof.driver = DatabaseKind::Db2;
        MetadataSnapshot db2Snap;
        db2Snap.driver = DatabaseKind::Db2;
        db2Snap.database = QStringLiteral("test");
        db2Snap.verified = true;
        db2Snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
        jdbc_extras_detail::supplementGenericJdbcMetadataExtras(db2Db, db2Prof, QStringLiteral("APP"), db2Snap, cancellation());
        MetadataCatalog db2Cat(std::make_shared<MetadataSnapshot>(db2Snap));
        QCOMPARE(db2Cat.listObjects(ctx, K::Tablespace, 10).size(), std::size_t(1));
        QCOMPARE(db2Cat.listObjects(ctx, K::Role, 10).size(), std::size_t(1));
    }
};

QTEST_MAIN(MetadataExtrasTest)
#include "metadata_extras_test.moc"
