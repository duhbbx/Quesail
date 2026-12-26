#include "editor.hpp"
#include "editor_diagnostics.hpp"
#include "editor_hover_preview.hpp"
#include "metadata_controller.hpp"
#include "source_pane.hpp"
#include "table_pane.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"

#include <QApplication>
#include <QDateTime>
#include <QLabel>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <atomic>
#include <memory>

namespace {

using namespace quesail::sql::compiler;

quesail::MetadataObject makeTableObject(const QString &database, const QString &schema, const QString &name,
                                        std::initializer_list<QPair<QString, QString>> columns,
                                        const QString &kind = QStringLiteral("table")) {
    quesail::MetadataObject obj;
    obj.kind = kind;
    obj.database = database;
    obj.schema = schema;
    obj.name = name;
    obj.key = quesail::metadataObjectFingerprint(obj.kind, obj.schema, obj.name);
    for (const auto &col : columns) {
        quesail::MetadataColumn c;
        c.name = col.first;
        c.type = col.second;
        obj.columns << c;
    }
    return obj;
}

quesail::MetadataObject makeRoutineObject(const QString &database, const QString &schema, const QString &name,
                                          bool procedure, int minArgs, int maxArgs,
                                          std::initializer_list<QPair<QString, QString>> params = {},
                                          const QString &returnType = QStringLiteral("integer")) {
    quesail::MetadataObject obj;
    obj.kind = procedure ? QStringLiteral("procedure") : QStringLiteral("function");
    obj.database = database;
    obj.schema = schema;
    obj.name = name;
    obj.minArgs = minArgs;
    obj.maxArgs = maxArgs;
    obj.type = returnType;
    obj.routineKind = procedure ? RoutineKind::Procedure : RoutineKind::Scalar;
    obj.key = quesail::metadataObjectFingerprint(obj.kind, obj.schema, obj.name);
    for (const auto &p : params) {
        quesail::MetadataColumn mp;
        mp.name = p.first;
        mp.type = p.second;
        mp.mode = QStringLiteral("IN");
        obj.columns << mp;
    }
    return obj;
}

std::shared_ptr<quesail::MetadataSnapshot> makeSnapshot(quesail::DatabaseKind driver, const QString &database,
                                                        const QString &schema, bool caseSensitive = false) {
    auto snap = std::make_shared<quesail::MetadataSnapshot>();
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

// Oracle MetadataCatalog deliberately returns tableLookupComplete() == false due to synonyms/DBLinks.
// Use an explicit wrapper in unit tests to verify compiler UnknownTable handling across Oracle-family dialects.
class CompleteOracleCatalog final : public CatalogSnapshot {
public:
    explicit CompleteOracleCatalog(quesail::MetadataSnapshotPtr snapshot)
        : snapshot_(snapshot), inner_(std::move(snapshot)) {}

    std::vector<TableDefinition> listRelations(const NameResolutionContext &ctx, std::size_t limit) const override {
        return inner_.listRelations(ctx, limit);
    }
    std::vector<RoutineDefinition> listRoutines(const NameResolutionContext &ctx, bool procedure, std::size_t limit) const override {
        return inner_.listRoutines(ctx, procedure, limit);
    }
    std::vector<TableDefinition> matchingRelations(const NameResolutionContext &ctx, std::size_t limit,
                                                   const RelationNameFilter &accept) const override {
        return inner_.matchingRelations(ctx, limit, accept);
    }
    std::vector<RoutineDefinition> matchingRoutines(const NameResolutionContext &ctx, bool procedure, std::size_t limit,
                                                      const RoutineNameFilter &accept) const override {
        return inner_.matchingRoutines(ctx, procedure, limit, accept);
    }
    std::optional<TableDefinition> findTable(const NameResolutionContext &ctx,
                                             const std::vector<std::string> &name) const override {
        return inner_.findTable(ctx, name);
    }
    std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &ctx,
                                                const std::vector<std::string> &name,
                                                bool procedure) const override {
        return inner_.findRoutines(ctx, name, procedure);
    }
    bool current() const override { return inner_.current(); }
    bool tableLookupComplete(const NameResolutionContext &, const std::vector<std::string> &) const override {
        return snapshot_ && snapshot_->usable() && snapshot_->tablesComplete;
    }
    bool routineLookupComplete(const NameResolutionContext &, const std::vector<std::string> &, bool) const override {
        return snapshot_ && snapshot_->usable() && snapshot_->routinesComplete;
    }
    bool relationNameEquals(std::string_view a, std::string_view b) const override {
        return inner_.relationNameEquals(a, b);
    }
    bool columnNameEquals(std::string_view a, std::string_view b) const override {
        return inner_.columnNameEquals(a, b);
    }

private:
    quesail::MetadataSnapshotPtr snapshot_;
    quesail::MetadataCatalog inner_;
};

bool hasDiagnosticCode(const std::vector<Diagnostic> &diagnostics, DiagnosticCode code) {
    return std::any_of(diagnostics.begin(), diagnostics.end(),
                       [code](const Diagnostic &d) { return d.code == code; });
}

bool hasCompletionLabel(const CompletionResult &res, std::string_view label) {
    return std::any_of(res.items.begin(), res.items.end(),
                       [&](const CompletionItem &item) { return item.label == label; });
}

LanguageOptions langFor(quesail::DatabaseKind kind, const QString &rawVersion = {}) {
    LanguageOptions opts;
    if (const auto profile = quesail::compilerProfileFor(kind))
        opts.extension = profile->extension;
    const auto versions = quesail::compilerServerVersions(
        kind, quesail::DatabaseVersion::Auto, quesail::DatabaseVersion::Auto, rawVersion);
    opts.oracleMajor = versions.oracleMajor;
    opts.postgresMajor = versions.postgresMajor;
    opts.sqlServerMajor = versions.sqlServerMajor;
    opts.mariaDbVersion = versions.mariaDbVersion;
    opts.mySqlVersion = versions.mySqlVersion;
    opts.tiDbVersion = versions.tiDbVersion;
    opts.oceanBaseVersion = versions.oceanBaseVersion;
    opts.openGaussVersion = versions.openGaussVersion;
    opts.nativeProductVersion = versions.nativeProductVersion;
    opts.openGaussMode = versions.openGaussMode;
    opts.postgresPackages = versions.postgresPackages;
    return opts;
}

}  // namespace

class ScriptEditorP0P1Test final : public QObject {
    Q_OBJECT

private slots:
    void testSourcePaneLiveDiagnosticsAndAcceptDefinitionContextRefresh() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("pg-conn");
        profile.name = QStringLiteral("PgProd");
        profile.driver = quesail::DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("appdb");

        quesail::CatalogNode node;
        node.kind = QStringLiteral("procedure");
        node.database = QStringLiteral("appdb");
        node.schema = QStringLiteral("public");
        node.name = QStringLiteral("p_demo");
        node.object = QStringLiteral("p_demo");

        SourcePane pane(profile, node, true);
        auto *statusLabel = pane.findChild<QLabel *>(QStringLiteral("sourceSqlCheckStatus"));
        QVERIFY(statusLabel != nullptr);

        auto snap = makeSnapshot(quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"));
        snap->objects << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("orders"),
                                         {{QStringLiteral("id"), QStringLiteral("int4")},
                                          {QStringLiteral("total"), QStringLiteral("numeric")}});
        pane.editor->setMetadataSnapshot(snap);

        quesail::SourceDefinition def;
        def.node = node;
        def.sql = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE public.p_demo() LANGUAGE plpgsql AS $$\nBEGIN\n"
            "  PERFORM 1 FROM public.missing_tbl;\nEND;\n$$;");
        pane.acceptDefinition(def);

        // Diagnostic controller runs async in worker thread; wait until live diagnostic status updates.
        QTRY_VERIFY_WITH_TIMEOUT(!pane.editor->diagnostics().isEmpty(), 5000);
        QVERIFY(statusLabel->text().contains(QStringLiteral("错误")) ||
                statusLabel->text().contains(QStringLiteral("提示")));

        // Updating database/schema in acceptDefinition must update diagnostic context & refresh baseline.
        quesail::SourceDefinition moved = def;
        moved.node.database = QStringLiteral("appdb2");
        moved.node.schema = QStringLiteral("billing");
        moved.sql = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE billing.p_demo() LANGUAGE plpgsql AS $$\nBEGIN\n"
            "  PERFORM 1 FROM billing.invoices;\nEND;\n$$;");
        pane.acceptDefinition(moved);

        auto snap2 = makeSnapshot(quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb2"), QStringLiteral("billing"));
        snap2->objects << makeTableObject(QStringLiteral("appdb2"), QStringLiteral("billing"), QStringLiteral("invoices"),
                                          {{QStringLiteral("id"), QStringLiteral("int4")}});
        pane.editor->setMetadataSnapshot(snap2);
        QTRY_VERIFY_WITH_TIMEOUT(pane.editor->diagnostics().isEmpty(), 5000);
        QCOMPARE(pane.desiredNode().database, QStringLiteral("appdb2"));
        QCOMPARE(pane.desiredNode().schema, QStringLiteral("billing"));
    }

    void testTablePaneTriggerPreservesBaseMetadataAndChecksUnknownTable() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("mysql-conn");
        profile.driver = quesail::DatabaseKind::MySQL;
        profile.database = QStringLiteral("shop");

        quesail::CatalogNode node;
        node.kind = QStringLiteral("table");
        node.database = QStringLiteral("shop");
        node.schema = QStringLiteral("shop");
        node.name = QStringLiteral("orders");
        node.object = QStringLiteral("orders");

        TablePane pane(profile, node, true);
        QVERIFY(pane.triggerSql != nullptr);
        auto *triggerStatus = pane.findChild<QLabel *>(QStringLiteral("tableTriggerCheckStatus"));
        QVERIFY(triggerStatus != nullptr);

        auto baseSnap = makeSnapshot(quesail::DatabaseKind::MySQL, QStringLiteral("shop"), QStringLiteral("shop"));
        baseSnap->objects << makeTableObject(QStringLiteral("shop"), QStringLiteral("shop"), QStringLiteral("audit_log"),
                                             {{QStringLiteral("order_id"), QStringLiteral("INT")}});
        pane.setBaseMetadataSnapshot(baseSnap);

        quesail::TableColumn c1;
        c1.name = QStringLiteral("id");
        c1.type = QStringLiteral("INT");
        pane.model->resetColumns({c1});

        // Re-apply base snapshot after model columns exist so triggerSql sees both draft `orders` and base `audit_log`.
        pane.setBaseMetadataSnapshot(baseSnap);

        const QString validSql = QStringLiteral(
            "CREATE TRIGGER trg_orders_ai AFTER INSERT ON `orders` FOR EACH ROW "
            "BEGIN INSERT INTO `audit_log` (`order_id`) VALUES (NEW.`id`); END;");
        pane.triggerSql->setPlainText(validSql);
        QTRY_VERIFY_WITH_TIMEOUT(triggerStatus->text() != QStringLiteral("等待检查…"), 5000);
        QVERIFY(pane.triggerSql->diagnostics().isEmpty());

        pane.triggerSql->setPlainText(QStringLiteral(
            "CREATE TRIGGER trg_orders_ai AFTER INSERT ON `orders` FOR EACH ROW "
            "BEGIN INSERT INTO `missing_audit` (`order_id`) VALUES (NEW.`id`); END;"));
        QTRY_VERIFY_WITH_TIMEOUT(!pane.triggerSql->diagnostics().isEmpty(), 5000);
    }

    void testMetadataControllerPackageSplitPaneAndGenericJdbcCatalog() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        quesail::ConnectionProfile oraProfile;
        oraProfile.id = QStringLiteral("ora-pkg");
        oraProfile.driver = quesail::DatabaseKind::Oracle;
        oraProfile.database = QStringLiteral("ORCL");

        quesail::CatalogNode specNode;
        specNode.kind = QStringLiteral("package");
        specNode.database = QStringLiteral("ORCL");
        specNode.schema = QStringLiteral("HR");
        specNode.name = QStringLiteral("emp_pkg");
        specNode.object = QStringLiteral("emp_pkg");
        quesail::CatalogNode bodyNode = specNode;
        bodyNode.kind = QStringLiteral("packageBody");

        auto *specPane = new SourcePane(oraProfile, specNode, true);
        auto *bodyPane = new SourcePane(oraProfile, bodyNode, true);
        auto *split = new PackageSplitPane(specPane, bodyPane, false);

        QTabWidget tabs;
        tabs.addTab(split, QStringLiteral("emp_pkg"));

        QVector<quesail::ConnectionProfile> profiles{oraProfile};
        quesail::QueryService queryService;
        MetadataController controller(queryService, tabs, profiles, dir.filePath(QStringLiteral("meta.db")), false);
        controller.updateContext(*split);

        // Generic JDBC snapshot matching PostgreSQL runtime dialect.
        auto jdbcSnap = makeSnapshot(quesail::DatabaseKind::CustomJdbc, QStringLiteral("appdb"), QStringLiteral("public"));
        jdbcSnap->objects << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("accounts"),
                                             {{QStringLiteral("id"), QStringLiteral("int4")},
                                              {QStringLiteral("email"), QStringLiteral("text")}});
        const auto versions = quesail::compilerVersionsWithMetadata(
            {}, quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), jdbcSnap);
        Q_UNUSED(versions);

        auto cancel = std::make_shared<std::atomic_bool>(false);
        const auto resOk = checkEditorSql(
            QStringLiteral("CREATE FUNCTION public.fn_ok() RETURNS int LANGUAGE sql AS $$ SELECT id FROM public.accounts; $$;"),
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"), cancel, jdbcSnap);
        QVERIFY(resOk.diagnostics.isEmpty());

        const auto resBad = checkEditorSql(
            QStringLiteral("CREATE FUNCTION public.fn_bad() RETURNS int LANGUAGE sql AS $$ SELECT id FROM public.missing_tbl; $$;"),
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"), cancel, jdbcSnap);
        QVERIFY(!resBad.diagnostics.isEmpty());
        QVERIFY(std::any_of(resBad.diagnostics.begin(), resBad.diagnostics.end(),
                            [](const SqlEditorDiagnostic &d) { return d.metadata && !d.error; }));
    }

    void testScriptBranchCatalogMarksAmbiguousAndRoutineArguments() {
        auto snap = makeSnapshot(quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"));
        snap->objects << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("t1"),
                                         {{QStringLiteral("id"), QStringLiteral("int4")}})
                      << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("t2"),
                                         {{QStringLiteral("id"), QStringLiteral("int4")}})
                      << makeRoutineObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("calc_sum"),
                                           false, 2, 2,
                                           {{QStringLiteral("a"), QStringLiteral("int4")},
                                            {QStringLiteral("b"), QStringLiteral("int4")}});
        auto cancel = std::make_shared<std::atomic_bool>(false);

        const auto ambiguousRes = checkEditorSql(
            QStringLiteral("CREATE FUNCTION public.f_amb() RETURNS int LANGUAGE sql AS $$ SELECT id FROM public.t1 JOIN public.t2 ON t1.id = t2.id; $$;"),
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"), cancel, snap);
        QVERIFY(std::any_of(ambiguousRes.diagnostics.begin(), ambiguousRes.diagnostics.end(),
                            [](const SqlEditorDiagnostic &d) { return d.metadata; }));

        const auto argCountRes = checkEditorSql(
            QStringLiteral("CREATE FUNCTION public.f_cnt() RETURNS int LANGUAGE sql AS $$ SELECT public.calc_sum(1); $$;"),
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"), cancel, snap);
        QVERIFY(std::any_of(argCountRes.diagnostics.begin(), argCountRes.diagnostics.end(),
                            [](const SqlEditorDiagnostic &d) { return d.metadata; }));

        const auto argNameRes = checkEditorSql(
            QStringLiteral("CREATE FUNCTION public.f_arg() RETURNS int LANGUAGE sql AS $$ SELECT public.calc_sum(wrong_arg => 1, b => 2); $$;"),
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"), cancel, snap);
        QVERIFY(std::any_of(argNameRes.diagnostics.begin(), argNameRes.diagnostics.end(),
                            [](const SqlEditorDiagnostic &d) { return d.metadata; }));
    }

    void testOracleAndOceanBaseOracleTriggersAndCompletion() {
        auto snap = makeSnapshot(quesail::DatabaseKind::Oracle, QStringLiteral("ORCL"), QStringLiteral("SALES"));
        snap->objects << makeTableObject(QStringLiteral("ORCL"), QStringLiteral("SALES"), QStringLiteral("orders"),
                                         {{QStringLiteral("id"), QStringLiteral("NUMBER")},
                                          {QStringLiteral("amount"), QStringLiteral("NUMBER")}})
                      << makeTableObject(QStringLiteral("ORCL"), QStringLiteral("SALES"), QStringLiteral("audit_log"),
                                         {{QStringLiteral("order_id"), QStringLiteral("NUMBER")},
                                          {QStringLiteral("old_amount"), QStringLiteral("NUMBER")},
                                          {QStringLiteral("new_amount"), QStringLiteral("NUMBER")}});
        CompleteOracleCatalog catalog(snap);
        NameResolutionContext scope{"ORCL", "SALES", Dialect::Oracle, {}};

        const std::string validTrigger =
            "CREATE OR REPLACE EDITIONABLE TRIGGER SALES.trg_orders_au "
            "AFTER UPDATE OF amount ON SALES.orders "
            "REFERENCING NEW AS n OLD AS o "
            "FOR EACH ROW "
            "ENABLE "
            "BEGIN "
            "  INSERT INTO SALES.audit_log (order_id, old_amount, new_amount) VALUES (:o.id, :o.amount, :n.amount); "
            "END;";

        for (const auto kind : {quesail::DatabaseKind::Oracle, quesail::DatabaseKind::OceanBaseOracle}) {
            const auto opts = langFor(kind);
            const auto okRes = checkSqlScript(Dialect::Oracle, validTrigger, opts, &catalog, scope);
            QVERIFY2(okRes.diagnostics.empty(), qPrintable(QString::fromStdString(
                okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));

            const std::string badTableSql =
                "CREATE OR REPLACE TRIGGER SALES.trg_bad "
                "BEFORE INSERT ON SALES.orders FOR EACH ROW "
                "BEGIN INSERT INTO SALES.missing_tbl (id) VALUES (:NEW.id); END;";
            const auto badTableRes = checkSqlScript(Dialect::Oracle, badTableSql, opts, &catalog, scope);
            QVERIFY(hasDiagnosticCode(badTableRes.diagnostics, DiagnosticCode::UnknownTable));

            const std::string badColSql =
                "CREATE OR REPLACE TRIGGER SALES.trg_bad_col "
                "BEFORE UPDATE OF no_such_col ON SALES.orders FOR EACH ROW "
                "BEGIN NULL; END;";
            const auto badColRes = checkSqlScript(Dialect::Oracle, badColSql, opts, &catalog, scope);
            QVERIFY(hasDiagnosticCode(badColRes.diagnostics, DiagnosticCode::UnknownColumn));

            const std::string prefix =
                "CREATE OR REPLACE TRIGGER SALES.trg_cmp BEFORE UPDATE ON SALES.orders FOR EACH ROW "
                "BEGIN INSERT INTO SALES.audit_log (new_amount) VALUES (:NEW.";
            CompletionOptions copts;
            copts.language = opts;
            const auto cmp = completeSql(Dialect::Oracle, prefix, prefix.size(), &catalog, scope, copts);
            QVERIFY(hasCompletionLabel(cmp, "amount"));
            QVERIFY(hasCompletionLabel(cmp, "id"));
        }
    }

    void testSqlServerTriggersInsertedDeletedGoAndCompletion() {
        auto snap = makeSnapshot(quesail::DatabaseKind::SQLServer, QStringLiteral("appdb"), QStringLiteral("sales"));
        snap->objects << makeTableObject(QStringLiteral("appdb"), QStringLiteral("sales"), QStringLiteral("orders"),
                                         {{QStringLiteral("id"), QStringLiteral("INT")},
                                          {QStringLiteral("total"), QStringLiteral("DECIMAL(10,2)")}})
                      << makeTableObject(QStringLiteral("appdb"), QStringLiteral("sales"), QStringLiteral("audit_log"),
                                         {{QStringLiteral("order_id"), QStringLiteral("INT")}});
        quesail::MetadataCatalog catalog(snap);
        NameResolutionContext scope{"appdb", "sales", Dialect::SQLServer, {}};
        const auto opts = langFor(quesail::DatabaseKind::SQLServer);

        const std::string validMultiBatch =
            "CREATE OR ALTER TRIGGER sales.trg_orders_ai ON sales.orders AFTER INSERT, UPDATE AS\n"
            "SET NOCOUNT ON;\n"
            "INSERT INTO sales.audit_log (order_id) SELECT i.id FROM inserted i;\n"
            "GO\n"
            "SELECT id FROM sales.orders;\n";
        const auto okRes = checkSqlScript(Dialect::SQLServer, validMultiBatch, opts, &catalog, scope);
        QVERIFY2(okRes.diagnostics.empty(), qPrintable(QString::fromStdString(
            okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));
        QCOMPARE(okRes.routines, std::size_t(1));

        const std::string alterBadTable =
            "ALTER TRIGGER sales.trg_orders_ai ON sales.no_such_orders AFTER INSERT AS "
            "BEGIN SELECT 1; END;";
        const auto badTableRes = checkSqlScript(Dialect::SQLServer, alterBadTable, opts, &catalog, scope);
        QVERIFY(hasDiagnosticCode(badTableRes.diagnostics, DiagnosticCode::UnknownTable));

        const std::string badColSql =
            "CREATE TRIGGER sales.trg_orders_col ON sales.orders AFTER INSERT AS "
            "SELECT i.no_such_col FROM inserted i;";
        const auto badColRes = checkSqlScript(Dialect::SQLServer, badColSql, opts, &catalog, scope);
        QVERIFY(hasDiagnosticCode(badColRes.diagnostics, DiagnosticCode::UnknownColumn));

        CompletionOptions copts;
        copts.language = opts;
        const std::string tableCmpSql =
            "CREATE TRIGGER sales.trg_cmp ON sales.orders AFTER INSERT AS SELECT * FROM ";
        const auto relCmp = completeSql(Dialect::SQLServer, tableCmpSql, tableCmpSql.size(), &catalog, scope, copts);
        QVERIFY(hasCompletionLabel(relCmp, "inserted"));
        QVERIFY(hasCompletionLabel(relCmp, "deleted"));

        const std::string colCmpSql =
            "CREATE TRIGGER sales.trg_cmp2 ON sales.orders AFTER INSERT AS SELECT inserted. FROM inserted";
        const auto dotPos = colCmpSql.find("inserted.") + std::string("inserted.").size();
        const auto colCmp = completeSql(Dialect::SQLServer, colCmpSql, dotPos, &catalog, scope, copts);
        QStringList gotColLabels;
        for (const auto &it : colCmp.items)
            gotColLabels << QString::fromStdString(it.label);
        QVERIFY2(hasCompletionLabel(colCmp, "id"),
                 qPrintable(QStringLiteral("parsedScope=%1 diags=%2 items=[%3]")
                                .arg(colCmp.parsedScope)
                                .arg(colCmp.diagnostics.size())
                                .arg(gotColLabels.join(QStringLiteral(", ")))));
        QVERIFY(hasCompletionLabel(colCmp, "total"));
    }

    void testMySqlExtendedDialectTriggers() {
        auto snap = makeSnapshot(quesail::DatabaseKind::MySQL, QStringLiteral("shop"), QStringLiteral("shop"));
        snap->objects << makeTableObject(QStringLiteral("shop"), QStringLiteral("shop"), QStringLiteral("orders"),
                                         {{QStringLiteral("id"), QStringLiteral("INT")}})
                      << makeTableObject(QStringLiteral("shop"), QStringLiteral("shop"), QStringLiteral("audit_log"),
                                         {{QStringLiteral("order_id"), QStringLiteral("INT")}});
        quesail::MetadataCatalog catalog(snap);

        const std::string okSql =
            "CREATE TRIGGER trg_orders AFTER INSERT ON orders FOR EACH ROW "
            "BEGIN INSERT INTO audit_log (order_id) VALUES (NEW.id); END;";
        const std::string badSql =
            "CREATE TRIGGER trg_orders AFTER INSERT ON orders FOR EACH ROW "
            "BEGIN INSERT INTO missing_audit (order_id) VALUES (NEW.id); END;";

        for (const auto kind : {quesail::DatabaseKind::GreatSql, quesail::DatabaseKind::PolarDbMySql}) {
            const auto dialect = quesail::compilerDialectFor(kind).value();
            const auto opts = langFor(kind);
            NameResolutionContext scope{"shop", "shop", dialect, {}};
            const auto okRes = checkSqlScript(dialect, okSql, opts, &catalog, scope);
            QVERIFY2(okRes.diagnostics.empty(), qPrintable(QString::fromStdString(
                okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));
            const auto badRes = checkSqlScript(dialect, badSql, opts, &catalog, scope);
            QVERIFY(hasDiagnosticCode(badRes.diagnostics, DiagnosticCode::UnknownTable));
        }

        // MariaDB Oracle compatibility mode trigger.
        {
            auto mariaOpts = langFor(quesail::DatabaseKind::MariaDB);
            mariaOpts.extension = SqlExtension::MariaDbOracle;
            NameResolutionContext scope{"shop", "shop", Dialect::MariaDB, {}};
            const auto okRes = checkSqlScript(Dialect::MariaDB, okSql, mariaOpts, &catalog, scope);
            QVERIFY2(okRes.diagnostics.empty(), qPrintable(QString::fromStdString(
                okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));
            const auto badRes = checkSqlScript(Dialect::MariaDB, badSql, mariaOpts, &catalog, scope);
            QVERIFY(hasDiagnosticCode(badRes.diagnostics, DiagnosticCode::UnknownTable));
        }
    }

    void testOracleFamilyRoutineFeaturesTriggersAndPackages() {
        auto snap = makeSnapshot(quesail::DatabaseKind::Oracle, QStringLiteral("ORCL"), QStringLiteral("SALES"));
        snap->objects << makeTableObject(QStringLiteral("ORCL"), QStringLiteral("SALES"), QStringLiteral("orders"),
                                         {{QStringLiteral("id"), QStringLiteral("NUMBER")},
                                          {QStringLiteral("amount"), QStringLiteral("NUMBER")}})
                      << makeTableObject(QStringLiteral("ORCL"), QStringLiteral("SALES"), QStringLiteral("audit_log"),
                                         {{QStringLiteral("order_id"), QStringLiteral("NUMBER")}});
        CompleteOracleCatalog catalog(snap);
        NameResolutionContext scope{"ORCL", "SALES", Dialect::Oracle, {}};

        const std::string script =
            "CREATE OR REPLACE PROCEDURE SALES.p_add(p_id IN NUMBER) AS BEGIN INSERT INTO SALES.audit_log (order_id) VALUES (p_id); END;\n"
            "CREATE OR REPLACE TRIGGER SALES.t_ord AFTER INSERT ON SALES.orders FOR EACH ROW "
            "BEGIN INSERT INTO SALES.audit_log (order_id) VALUES (:NEW.id); END;\n"
            "CREATE OR REPLACE PACKAGE SALES.pkg_demo AS PROCEDURE run_it(p_id IN NUMBER); END pkg_demo;\n"
            "CREATE OR REPLACE PACKAGE BODY SALES.pkg_demo AS PROCEDURE run_it(p_id IN NUMBER) AS "
            "BEGIN INSERT INTO SALES.audit_log (order_id) VALUES (p_id); END run_it; END pkg_demo;";

        const std::string badProc =
            "CREATE OR REPLACE PROCEDURE SALES.p_bad AS BEGIN INSERT INTO SALES.missing_tbl VALUES (1); END;";

        for (const auto kind : {quesail::DatabaseKind::YashanDb,
                                quesail::DatabaseKind::Oscar,
                                quesail::DatabaseKind::SunDb,
                                quesail::DatabaseKind::XuguDb}) {
            const auto profile = quesail::compilerProfileFor(kind);
            QVERIFY(profile.has_value());
            QVERIFY(hasFeatureGrammar(*profile, SqlFeature::RoutineSqlBody));
            const auto opts = langFor(kind);
            const auto okRes = checkSqlScript(Dialect::Oracle, script, opts, &catalog, scope);
            QVERIFY2(okRes.diagnostics.empty(), qPrintable(QString::fromStdString(
                okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));
            const auto badRes = checkSqlScript(Dialect::Oracle, badProc, opts, &catalog, scope);
            QVERIFY(hasDiagnosticCode(badRes.diagnostics, DiagnosticCode::UnknownTable));
        }
    }

    void testPackageSpecAndBodyForMariaDbOracleOpenGaussMogDbKingbase() {
        const auto mogProfile = quesail::compilerProfileFor(quesail::DatabaseKind::MogDb);
        QVERIFY(mogProfile.has_value());
        QCOMPARE(mogProfile->extension, SqlExtension::OpenGauss);
        QVERIFY(quesail::compilerServerVersions(quesail::DatabaseKind::Kingbase,
                                                quesail::DatabaseVersion::Auto,
                                                quesail::DatabaseVersion::Auto, {})
                    .postgresPackages);

        // MariaDB Oracle mode package + body.
        {
            auto snap = makeSnapshot(quesail::DatabaseKind::MariaDB, QStringLiteral("sales"), QStringLiteral("sales"));
            snap->objects << makeTableObject(QStringLiteral("sales"), QStringLiteral("sales"), QStringLiteral("orders"),
                                             {{QStringLiteral("id"), QStringLiteral("INT")}});
            quesail::MetadataCatalog catalog(snap);
            auto opts = langFor(quesail::DatabaseKind::MariaDB);
            opts.extension = SqlExtension::MariaDbOracle;
            NameResolutionContext scope{"sales", "sales", Dialect::MariaDB, {}};
            const std::string okPkg =
                "CREATE OR REPLACE PACKAGE sales.pkg_m IS PROCEDURE p_ok; END;\n"
                "CREATE OR REPLACE DEFINER = CURRENT_USER PACKAGE BODY IF NOT EXISTS sales.pkg_m IS "
                "PROCEDURE p_ok IS BEGIN INSERT INTO sales.orders (id) VALUES (1); END; END;";
            const auto okRes = checkSqlScript(Dialect::MariaDB, okPkg, opts, &catalog, scope);
            QVERIFY2(okRes.diagnostics.empty(), qPrintable(QString::fromStdString(
                okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));

            const std::string badPkg =
                "CREATE PACKAGE BODY sales.pkg_m2 IS PROCEDURE p_bad IS "
                "BEGIN INSERT INTO sales.missing_orders (id) VALUES (1); END; END;";
            const auto badRes = checkSqlScript(Dialect::MariaDB, badPkg, opts, &catalog, scope);
            QVERIFY(hasDiagnosticCode(badRes.diagnostics, DiagnosticCode::UnknownTable));
        }

        // OpenGauss, MogDb, and Kingbase package + body.
        for (const auto kind : {quesail::DatabaseKind::OpenGauss,
                                quesail::DatabaseKind::MogDb,
                                quesail::DatabaseKind::Kingbase}) {
            auto snap = makeSnapshot(kind, QStringLiteral("appdb"), QStringLiteral("public"));
            snap->objects << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("orders"),
                                             {{QStringLiteral("id"), QStringLiteral("INT")}});
            quesail::MetadataCatalog catalog(snap);
            const auto opts = langFor(kind);
            NameResolutionContext scope{"appdb", "public", Dialect::PostgreSQL, {}};

            const std::string okPkg =
                "CREATE OR REPLACE PACKAGE public.pkg_pg IS PROCEDURE p_ok; END pkg_pg;\n"
                "CREATE OR REPLACE PACKAGE BODY public.pkg_pg IS PROCEDURE p_ok AS "
                "BEGIN INSERT INTO public.orders (id) VALUES (1); END p_ok; END pkg_pg;";
            const auto okRes = checkSqlScript(Dialect::PostgreSQL, okPkg, opts, &catalog, scope);
            QVERIFY2(okRes.diagnostics.empty(), qPrintable(QString::fromStdString(
                okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));

            const std::string badPkg =
                "CREATE OR REPLACE PACKAGE BODY public.pkg_pg_bad IS PROCEDURE p_bad AS "
                "BEGIN INSERT INTO public.no_such_table (id) VALUES (1); END p_bad; END pkg_pg_bad;";
            const auto badRes = checkSqlScript(Dialect::PostgreSQL, badPkg, opts, &catalog, scope);
            QVERIFY(hasDiagnosticCode(badRes.diagnostics, DiagnosticCode::UnknownTable));
        }
    }

    void testMySqlScriptContextTablesAndOperatorColumn() {
        auto snap = makeSnapshot(quesail::DatabaseKind::MySQL, QStringLiteral("test"), QStringLiteral("test"));
        snap->tablesComplete = true;
        quesail::MetadataCatalog catalog(snap);
        const auto opts = langFor(quesail::DatabaseKind::MySQL);
        NameResolutionContext scope{"test", "test", Dialect::MySQL, {}};

        const std::string script =
            "CREATE TABLE IF NOT EXISTS ec_customer (\n"
            "    customer_id BIGINT PRIMARY KEY\n"
            ") ENGINE=InnoDB;\n"
            "CREATE TABLE IF NOT EXISTS ec_order (\n"
            "    order_id BIGINT PRIMARY KEY,\n"
            "    customer_id BIGINT NOT NULL,\n"
            "    pay_amount DECIMAL(14,2) NOT NULL DEFAULT 0.00,\n"
            "    order_status VARCHAR(20) NOT NULL,\n"
            "    created_at DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,\n"
            "    CONSTRAINT fk_ec_order_cust FOREIGN KEY (customer_id) REFERENCES ec_customer(customer_id)\n"
            ") ENGINE=InnoDB;\n"
            "CREATE TABLE IF NOT EXISTS log_track (\n"
            "    track_id BIGINT AUTO_INCREMENT PRIMARY KEY,\n"
            "    waybill_id BIGINT NOT NULL,\n"
            "    operator VARCHAR(100)\n"
            ") ENGINE=InnoDB;\n"
            "CREATE OR REPLACE VIEW v_ec_customer_profile AS\n"
            "WITH order_agg AS (\n"
            "    SELECT customer_id, COUNT(*) AS order_cnt, SUM(pay_amount) AS total_pay\n"
            "    FROM ec_order\n"
            "    WHERE order_status <> 'CANCELLED'\n"
            "    GROUP BY customer_id\n"
            ")\n"
            "SELECT * FROM order_agg;\n"
            "DELIMITER //\n"
            "CREATE FUNCTION IF NOT EXISTS fn_ec_customer_tier(p_total DECIMAL(14,2))\n"
            "RETURNS VARCHAR(20)\n"
            "DETERMINISTIC\n"
            "BEGIN\n"
            "    IF p_total > 100000 THEN RETURN 'DIAMOND'; END IF;\n"
            "    RETURN 'NORMAL';\n"
            "END //\n"
            "DELIMITER ;\n"
            "CREATE EVENT IF NOT EXISTS ev_iot_cleanup\n"
            "ON SCHEDULE EVERY 1 DAY\n"
            "STARTS CURRENT_TIMESTAMP + INTERVAL 1 HOUR\n"
            "DO\n"
            "    DELETE FROM ec_order WHERE created_at < DATE_SUB(NOW(), INTERVAL 30 DAY);\n"
            "ANALYZE TABLE ec_order;\n"
            "EXPLAIN SELECT * FROM ec_order WHERE customer_id = 1;\n"
            "EXPLAIN ANALYZE SELECT * FROM v_ec_customer_profile;\n";

        const auto okRes = checkSqlScript(Dialect::MySQL, script, opts, &catalog, scope);
        QVERIFY2(!hasDiagnosticCode(okRes.diagnostics, DiagnosticCode::UnknownTable),
                 qPrintable(QString::fromStdString(okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));
        QVERIFY2(okRes.diagnostics.empty(),
                 qPrintable(QString::fromStdString(okRes.diagnostics.empty() ? std::string() : okRes.diagnostics.front().message)));

        const auto missingRes = checkSqlScript(Dialect::MySQL, "SELECT * FROM missing_tbl;", opts, &catalog, scope);
        QVERIFY(hasDiagnosticCode(missingRes.diagnostics, DiagnosticCode::UnknownTable));

        // Broken CREATE TABLE must not trigger cascading UnknownTable on later SELECT.
        const std::string brokenScript =
            "CREATE TABLE IF NOT EXISTS broken_tbl (id INT, INVALID SYNTAX %%%);\n"
            "SELECT * FROM broken_tbl;\n";
        const auto brokenRes = checkSqlScript(Dialect::MySQL, brokenScript, opts, &catalog, scope);
        QVERIFY(!brokenRes.diagnostics.empty());
        QVERIFY(!hasDiagnosticCode(brokenRes.diagnostics, DiagnosticCode::UnknownTable));
    }

    void testMySqlInformationSchemaCaseInsensitiveLookup() {
        using namespace quesail;
        using namespace quesail::sql::compiler;

        auto makeObject = [](const QString &db, const QString &schema, const QString &name,
                             const QStringList &cols) {
            MetadataObject obj;
            obj.database = db;
            obj.schema = schema;
            obj.name = name;
            obj.key = schema + QLatin1Char('.') + name;
            obj.kind = QStringLiteral("view");
            int ordinal = 1;
            for (const auto &col : cols)
                obj.columns.push_back({col, QStringLiteral("varchar(64)"), {}, ordinal++});
            return obj;
        };

        auto app = makeSnapshot(DatabaseKind::MySQL, QStringLiteral("app"),
                                QStringLiteral("app"), /*caseSensitive=*/true);
        app->profileId = QStringLiteral("p1");
        app->objects.push_back(makeObject(QStringLiteral("app"), QStringLiteral("app"),
                                          QStringLiteral("orders"), {QStringLiteral("id")}));
        app->objects.back().kind = QStringLiteral("table");

        auto info = makeSnapshot(DatabaseKind::MySQL,
                                 QStringLiteral("information_schema"),
                                 QStringLiteral("information_schema"), /*caseSensitive=*/true);
        info->profileId = QStringLiteral("p1");
        info->objects.push_back(makeObject(QStringLiteral("information_schema"),
                                           QStringLiteral("INFORMATION_SCHEMA"),
                                           QStringLiteral("TABLES"),
                                           {QStringLiteral("TABLE_SCHEMA"), QStringLiteral("TABLE_NAME"),
                                            QStringLiteral("AUTO_INCREMENT")}));
        info->objects.push_back(makeObject(QStringLiteral("information_schema"),
                                           QStringLiteral("information_schema"),
                                           QStringLiteral("COLUMNS"),
                                           {QStringLiteral("TABLE_SCHEMA"), QStringLiteral("TABLE_NAME"),
                                            QStringLiteral("COLUMN_NAME"), QStringLiteral("EXTRA")}));
        info->objects.push_back(makeObject(QStringLiteral("information_schema"),
                                           QStringLiteral("INFORMATION_SCHEMA"),
                                           QStringLiteral("TABLE_CONSTRAINTS"),
                                           {QStringLiteral("TABLE_SCHEMA"), QStringLiteral("TABLE_NAME"),
                                            QStringLiteral("CONSTRAINT_TYPE"), QStringLiteral("CONSTRAINT_NAME")}));
        info->objects.push_back(makeObject(QStringLiteral("information_schema"),
                                           QStringLiteral("INFORMATION_SCHEMA"),
                                           QStringLiteral("INNODB_TRX"),
                                           {QStringLiteral("trx_id")}));

        auto archive = makeSnapshot(DatabaseKind::MySQL,
                                    QStringLiteral("ARCHIVE"), QStringLiteral("ARCHIVE"),
                                    /*caseSensitive=*/true);
        archive->profileId = QStringLiteral("p1");
        archive->objects.push_back(makeObject(QStringLiteral("ARCHIVE"), QStringLiteral("ARCHIVE"),
                                              QStringLiteral("events"), {QStringLiteral("id")}));
        archive->objects.back().kind = QStringLiteral("table");

        MetadataCatalog catalog(app, {info, archive});
        const NameResolutionContext local{"app", "app", Dialect::MySQL};

        const auto tablesOk = compile(
            Dialect::MySQL,
            "SELECT table_schema, table_name, auto_increment FROM information_schema.tables;",
            {}, &catalog, local);
        QVERIFY(!hasDiagnosticCode(tablesOk->diagnostics, DiagnosticCode::UnknownTable));
        QVERIFY(tablesOk->ok());

        const auto tablesUpperOk = compile(
            Dialect::MySQL,
            "SELECT table_schema, table_name FROM INFORMATION_SCHEMA.tables;",
            {}, &catalog, local);
        QVERIFY(!hasDiagnosticCode(tablesUpperOk->diagnostics, DiagnosticCode::UnknownTable));
        QVERIFY(tablesUpperOk->ok());

        const auto tcAndTrxOk = compile(
            Dialect::MySQL,
            "SELECT c.constraint_name FROM information_schema.table_constraints c "
            "JOIN information_schema.innodb_trx t ON t.trx_id = c.constraint_name;",
            {}, &catalog, local);
        QVERIFY(!hasDiagnosticCode(tcAndTrxOk->diagnostics, DiagnosticCode::UnknownTable));
        QVERIFY(tcAndTrxOk->ok());

        const auto colBad = compile(
            Dialect::MySQL,
            "SELECT table_schema, table_name, column_name, auto_increment "
            "FROM information_schema.columns WHERE extra = 'auto_increment';",
            {}, &catalog, local);
        QVERIFY(!hasDiagnosticCode(colBad->diagnostics, DiagnosticCode::UnknownTable));
        QVERIFY(hasDiagnosticCode(colBad->diagnostics, DiagnosticCode::UnknownColumn));

        // Regular user databases with caseSensitive = true remain case-sensitive.
        QVERIFY(catalog.findTable(local, {"ARCHIVE", "events"}).has_value());
        QVERIFY(!catalog.findTable(local, {"archive", "events"}).has_value());
    }

    void testSystemDatabaseTieredTtl() {
        using namespace quesail;
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const qint64 min = 60 * 1000;

        auto make = [&](DatabaseKind driver, const QString &db, qint64 ageMs) {
            auto s = makeSnapshot(driver, db, db, false);
            s->refreshedMs = now - ageMs;
            return s;
        };

        for (const auto &db : {QStringLiteral("information_schema"), QStringLiteral("performance_schema"),
                               QStringLiteral("sys"), QStringLiteral("mysql")}) {
            const auto fresh = make(DatabaseKind::MySQL, db, 30 * min);
            QVERIFY(fresh->isSystemDatabaseSnapshot());
            QVERIFY(fresh->usable(now));
            const auto expired = make(DatabaseKind::MySQL, db, 61 * min);
            QVERIFY(!expired->usable(now));
        }
        const auto mssqlMaster = make(DatabaseKind::SQLServer, QStringLiteral("master"), 30 * min);
        QVERIFY(mssqlMaster->isSystemDatabaseSnapshot());
        QVERIFY(mssqlMaster->usable(now));
        QVERIFY(!make(DatabaseKind::SQLServer, QStringLiteral("master"), 61 * min)->usable(now));

        const auto userFresh = make(DatabaseKind::MySQL, QStringLiteral("app"), 4 * min);
        QVERIFY(!userFresh->isSystemDatabaseSnapshot());
        QVERIFY(userFresh->usable(now));
        QVERIFY(!make(DatabaseKind::MySQL, QStringLiteral("app"), 6 * min)->usable(now));
    }

    void testReferencedDatabasesExtraction() {
        using namespace quesail;
        auto addDb = [](MetadataSnapshot &snap, const QString &name) {
            MetadataObject obj;
            obj.kind = QStringLiteral("database");
            obj.name = name;
            obj.key = QStringLiteral("db:") + name;
            snap.objects.push_back(std::move(obj));
        };

        auto primary = makeSnapshot(DatabaseKind::MySQL, QStringLiteral("app"),
                                    QStringLiteral("app"), /*caseSensitive=*/true);
        for (const auto &db : {QStringLiteral("app"), QStringLiteral("information_schema"),
                               QStringLiteral("performance_schema"), QStringLiteral("sys"),
                               QStringLiteral("order_db"), QStringLiteral("ARCHIVE"),
                               QStringLiteral("extra_db")})
            addDb(*primary, db);

        const QString sql = QStringLiteral(
            "SELECT o.id, t.table_name FROM performance_schema.threads p "
            "JOIN sys.innodb_lock_waits w ON w.wait_pid = p.thread_id "
            "JOIN order_db.orders o ON o.id = 1 "
            "JOIN ghost_db.missing g ON g.id = 1 "
            "JOIN archive.ignored ig ON ig.id = 1 "
            "JOIN INFORMATION_SCHEMA.tables t ON t.table_name = 'x'; "
            "USE ARCHIVE; "
            "SELECT * FROM extra_db.items;");
        const auto refs = MetadataController::referencedDatabasesForSql(sql, DatabaseKind::MySQL, *primary);
        // Deduplicated and capped at 4; ignores aliases (o, t), ghost_db, and lowercase archive when caseSensitive=true.
        QCOMPARE(refs.size(), 4);
        QCOMPARE(refs.at(0), QStringLiteral("performance_schema"));
        QCOMPARE(refs.at(1), QStringLiteral("sys"));
        QCOMPARE(refs.at(2), QStringLiteral("order_db"));
        QCOMPARE(refs.at(3), QStringLiteral("information_schema"));

        auto mssql = makeSnapshot(DatabaseKind::SQLServer, QStringLiteral("app"),
                                  QStringLiteral("dbo"), /*caseSensitive=*/false);
        addDb(*mssql, QStringLiteral("app"));
        addDb(*mssql, QStringLiteral("archive"));
        addDb(*mssql, QStringLiteral("master"));
        const auto msRefs = MetadataController::referencedDatabasesForSql(
            QStringLiteral("SELECT * FROM archive.dbo.orders; SELECT name FROM master.sys.databases;"),
            DatabaseKind::SQLServer, *mssql);
        QCOMPARE(msRefs, (QStringList{QStringLiteral("archive"), QStringLiteral("master")}));
    }

    void testMySqlEditorDiagnosticsUseRelatedSnapshots() {
        using namespace quesail;
        auto makeObj = [](const QString &db, const QString &schema, const QString &name,
                          const QString &kind, const QStringList &cols) {
            MetadataObject obj;
            obj.database = db;
            obj.schema = schema;
            obj.name = name;
            obj.key = schema + QLatin1Char('.') + name;
            obj.kind = kind;
            int ord = 1;
            for (const auto &c : cols)
                obj.columns.push_back({c, QStringLiteral("varchar(64)"), {}, ord++});
            return obj;
        };
        auto app = makeSnapshot(DatabaseKind::MySQL, QStringLiteral("app"),
                                QString{}, /*caseSensitive=*/true);
        app->profileId = QStringLiteral("p1");
        app->searchPath = {QStringLiteral("app")};
        app->objects.push_back(makeObj(QStringLiteral("app"), QStringLiteral("app"),
                                       QStringLiteral("orders"), QStringLiteral("table"),
                                       {QStringLiteral("id")}));
        auto info = makeSnapshot(DatabaseKind::MySQL, QStringLiteral("information_schema"),
                                 QString{}, /*caseSensitive=*/true);
        info->profileId = QStringLiteral("p1");
        info->searchPath = {QStringLiteral("information_schema")};
        info->objects.push_back(makeObj(QStringLiteral("information_schema"),
                                        QStringLiteral("INFORMATION_SCHEMA"),
                                        QStringLiteral("TABLES"), QStringLiteral("view"),
                                        {QStringLiteral("TABLE_SCHEMA"), QStringLiteral("TABLE_NAME"),
                                         QStringLiteral("AUTO_INCREMENT")}));
        info->objects.push_back(makeObj(QStringLiteral("information_schema"),
                                        QStringLiteral("INFORMATION_SCHEMA"),
                                        QStringLiteral("COLUMNS"), QStringLiteral("view"),
                                        {QStringLiteral("TABLE_SCHEMA"), QStringLiteral("TABLE_NAME"),
                                         QStringLiteral("COLUMN_NAME"), QStringLiteral("EXTRA")}));

        SqlEditor editor;
        editor.setDiagnosticContext(DatabaseKind::MySQL, QStringLiteral("app"), {});
        editor.setMetadataSnapshot(app, {info});

        editor.setPlainText(QStringLiteral(
            "SELECT table_schema, table_name, auto_increment FROM information_schema.tables;"));
        QTRY_VERIFY_WITH_TIMEOUT(editor.diagnostics().isEmpty(), 4000);

        const QString badSql = QStringLiteral(
            "SELECT table_schema, table_name, column_name, auto_increment "
            "FROM information_schema.columns WHERE extra = 'auto_increment';");
        editor.setPlainText(badSql);
        QTRY_VERIFY_WITH_TIMEOUT(!editor.diagnostics().isEmpty(), 4000);
        const auto &marks = editor.diagnostics();
        QVERIFY(std::any_of(marks.cbegin(), marks.cend(), [&](const auto &m) {
            return m.metadata && badSql.mid(m.begin, m.end - m.begin) == QLatin1String("auto_increment");
        }));
        QVERIFY(std::none_of(marks.cbegin(), marks.cend(), [&](const auto &m) {
            return m.message.contains(QStringLiteral("未找到该表"));
        }));
    }

    void mysqlProcedureTempTableJumpAndHover() {
        const QString script = QStringLiteral(
            "DELIMITER $$\n"
            "\n"
            "DROP PROCEDURE IF EXISTS sp_temp_table_demo$$\n"
            "\n"
            "CREATE PROCEDURE sp_temp_table_demo()\n"
            "BEGIN\n"
            "    -- 1. 先清理同名临时表（避免重复调用时冲突）\n"
            "    DROP TEMPORARY TABLE IF EXISTS tmp_order_summary;\n"
            "\n"
            "    -- 2. 创建临时表：注意不要加库名前缀\n"
            "    CREATE TEMPORARY TABLE tmp_order_summary (\n"
            "        user_id INT NOT NULL,\n"
            "        order_count INT NOT NULL DEFAULT 0,\n"
            "        total_amount DECIMAL(12,2) NOT NULL DEFAULT 0.00\n"
            "    ) ENGINE=InnoDB;\n"
            "\n"
            "    -- 3. 向临时表写入数据（引用时表名与创建时完全一致）\n"
            "    INSERT INTO tmp_order_summary (user_id, order_count, total_amount)\n"
            "    SELECT user_id, COUNT(*), SUM(total_price)\n"
            "    FROM orders\n"
            "    GROUP BY user_id;\n"
            "\n"
            "    -- 4. 在存储过程内查询临时表\n"
            "    SELECT * FROM tmp_order_summary;\n"
            "\n"
            "    -- 5. 可选：用完后清理（会话结束时也会自动删除）\n"
            "    DROP TEMPORARY TABLE IF EXISTS tmp_order_summary;\n"
            "END$$\n"
            "\n"
            "DELIMITER ;\n");

        auto snap = makeSnapshot(quesail::DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("app"));
        snap->objects << makeTableObject(QStringLiteral("app"), QStringLiteral("app"), QStringLiteral("orders"),
                                         {{QStringLiteral("user_id"), QStringLiteral("INT")},
                                          {QStringLiteral("total_price"), QStringLiteral("DECIMAL(12,2)")}});

        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::MySQL;
        profile.database = QStringLiteral("app");
        const QByteArray utf8 = script.toUtf8();
        const auto spans = quesail::sql::splitStatements(
            std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())), quesail::sql::Dialect::MySQL);
        const auto analysis = quesail::analyzeQueryScript(
            profile, QStringLiteral("app"),
            std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())), spans, {});
        for (const auto &st : analysis.statements) {
            QVERIFY2(st.state == quesail::SqlAnalysisState::Parsed,
                     qPrintable(QStringLiteral("Statement %1 failed: %2").arg(st.index).arg(st.detail)));
        }

        SqlEditor editor;
        editor.setDiagnosticContext(quesail::DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("app"));
        editor.setMetadataSnapshot(snap, {});
        editor.setPlainText(script);

        const int defPos = script.indexOf(QStringLiteral("tmp_order_summary"),
                                          script.indexOf(QStringLiteral("CREATE TEMPORARY TABLE")));
        const int usePos = script.indexOf(QStringLiteral("tmp_order_summary"),
                                          script.indexOf(QStringLiteral("SELECT * FROM")));
        QVERIFY(defPos >= 0 && usePos > defPos);

        QTextCursor c = editor.textCursor();
        c.setPosition(usePos + 2);
        editor.setTextCursor(c);
        QVERIFY(editor.triggerDefinitionJump());
        QCOMPARE(editor.textCursor().position(), defPos);

        const std::size_t useByte = static_cast<std::size_t>(script.left(usePos + 2).toUtf8().size());
        quesail::MetadataCatalog cat(snap);
        const NameResolutionContext ctx{"app", "app", Dialect::MySQL};
        const auto sym = inspectSqlSymbolInScript(Dialect::MySQL, utf8.toStdString(), {}, &cat, ctx, useByte);
        const auto preview = quesail::ui::buildLocalSymbolObjectHoverPreview(sym);
        QVERIFY(preview.title.contains(QStringLiteral("tmp_order_summary")));
        QVERIFY(preview.title.contains(QStringLiteral("临时表")));
        QCOMPARE(preview.columns.size(), 3);
        QCOMPARE(preview.columns[0].name, QStringLiteral("user_id"));
        QCOMPARE(preview.columns[0].type, QStringLiteral("INT"));
        QVERIFY(preview.columns[0].comment.contains(QStringLiteral("NOT NULL")));
        QCOMPARE(preview.columns[1].name, QStringLiteral("order_count"));
        QVERIFY(preview.columns[1].comment.contains(QStringLiteral("DEFAULT 0")));
        QCOMPARE(preview.columns[2].name, QStringLiteral("total_amount"));
        QCOMPARE(preview.columns[2].type, QStringLiteral("DECIMAL(12,2)"));
        QVERIFY(preview.columns[2].comment.contains(QStringLiteral("DEFAULT 0.00")));
        QVERIFY(preview.footer.contains(QStringLiteral("F12")));
    }

    void postgresProcedureParametersWithoutTableMetadataHaveNoFalseUnsupportedDiagnostic() {
        const QString sql = QStringLiteral(R"(
CREATE OR REPLACE PROCEDURE public.prc_create_order(
    p_order_no      IN  VARCHAR,
    p_customer_id   IN  BIGINT,
    p_product_id    IN  BIGINT,
    p_quantity      IN  INT,
    p_order_id      OUT BIGINT,
    p_result_msg    OUT VARCHAR
)
LANGUAGE plpgsql
AS $$
DECLARE
    v_price     NUMERIC(12,2);
    v_stock     INT;
    v_total     NUMERIC(14,2);
BEGIN
    IF NOT EXISTS (SELECT 1 FROM public.t_customer WHERE customer_id = p_customer_id) THEN
        RAISE EXCEPTION '客户不存在: %', p_customer_id;
    END IF;

    SELECT unit_price, stock_qty INTO v_price, v_stock
    FROM public.t_product
    WHERE product_id = p_product_id
    FOR UPDATE;
END;
$$;
)");
        auto cancel = std::make_shared<std::atomic_bool>(false);

        // Case A: no table metadata — internal precedence guard must not surface as UnsupportedSyntax.
        const auto noMeta = checkEditorSql(
            sql, quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"), cancel);
        for (const auto &d : noMeta.diagnostics) {
            QVERIFY2(!d.message.contains(QStringLiteral("cannot resolve column/local-variable precedence")),
                     qPrintable(d.message));
            QVERIFY2(!d.message.contains(QStringLiteral("本地解析器暂未覆盖")),
                     qPrintable(d.message));
        }
        QVERIFY2(!noMeta.status.contains(QStringLiteral("部分语法未覆盖")),
                 qPrintable(noMeta.status));

        // Case B: complete table metadata with a real parameter/column conflict must still report it.
        auto conflictSnap = makeSnapshot(quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"));
        conflictSnap->objects
            << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("t_customer"),
                               {{QStringLiteral("customer_id"), QStringLiteral("bigint")},
                                {QStringLiteral("p_customer_id"), QStringLiteral("bigint")}})
            << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("t_product"),
                               {{QStringLiteral("product_id"), QStringLiteral("bigint")},
                                {QStringLiteral("unit_price"), QStringLiteral("numeric")},
                                {QStringLiteral("stock_qty"), QStringLiteral("int4")}});
        const auto conflictRes = checkEditorSql(
            sql, quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"), cancel, conflictSnap);
        QVERIFY2(std::any_of(conflictRes.diagnostics.begin(), conflictRes.diagnostics.end(),
                             [&](const SqlEditorDiagnostic &d) {
                                 return sql.mid(d.begin, d.end - d.begin) == QStringLiteral("p_customer_id") &&
                                        (d.message.contains(QStringLiteral("冲突")) ||
                                         d.message.contains(QStringLiteral("conflict")) ||
                                         d.message.contains(QStringLiteral("ambiguous")) ||
                                         d.message.contains(QStringLiteral("歧义")));
                             }),
                 qPrintable(conflictRes.status));

        // Case C: complete table metadata without conflict — 0 errors and 0 unsupported diagnostics.
        auto cleanSnap = makeSnapshot(quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"));
        cleanSnap->objects
            << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("t_customer"),
                               {{QStringLiteral("customer_id"), QStringLiteral("bigint")}})
            << makeTableObject(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("t_product"),
                               {{QStringLiteral("product_id"), QStringLiteral("bigint")},
                                {QStringLiteral("unit_price"), QStringLiteral("numeric")},
                                {QStringLiteral("stock_qty"), QStringLiteral("int4")}});
        const auto cleanRes = checkEditorSql(
            sql, quesail::DatabaseKind::PostgreSQL, QStringLiteral("appdb"), QStringLiteral("public"), cancel, cleanSnap);
        for (const auto &d : cleanRes.diagnostics) {
            QVERIFY2(!d.error, qPrintable(d.message));
            QVERIFY2(!d.message.contains(QStringLiteral("本地解析器暂未覆盖")), qPrintable(d.message));
        }
        QVERIFY2(!cleanRes.status.contains(QStringLiteral("部分语法未覆盖")),
                 qPrintable(cleanRes.status));
    }
};

QTEST_MAIN(ScriptEditorP0P1Test)
#include "script_editor_p0_p1_test.moc"
