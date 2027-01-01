// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/bulk_tables.hpp"
#include "quesail/database.hpp"
#include "quesail/sql/compiler/compiler.hpp"

#include <QtTest/QtTest>

using namespace quesail;

namespace {

CatalogNode makeTable(const QString& schema, const QString& name, const QString& database = {}) {
    CatalogNode n;
    n.kind = QStringLiteral("table");
    n.database = database;
    n.schema = schema;
    n.name = n.object = name;
    return n;
}

CatalogNode makeMysqlTable(const QString& db, const QString& name, const QString& engine = QStringLiteral("InnoDB")) {
    CatalogNode n;
    n.kind = QStringLiteral("table");
    n.database = db;
    n.name = n.object = name;
    n.tableProperties.insert(QStringLiteral("ENGINE"), engine);
    return n;
}

ConnectionProfile makeProfile(DatabaseKind kind, const QString& database = QStringLiteral("testdb")) {
    ConnectionProfile p;
    p.id = QStringLiteral("bulk-policy-test");
    p.name = QStringLiteral("Bulk Policy Test");
    p.driver = kind;
    p.database = database;
    return p;
}

class MockDamengBulkDb final : public Database {
public:
    QStringList executedSql;
    QString failSubstring;
    int failOnMatchNumber = 1;
    int matchCount = 0;
    QVector<QVector<QVariant>> tableRows = {
        {QStringLiteral("CUSTOMERS"), QStringLiteral("TABLE"), QVariant{}, QStringLiteral("")},
        {QStringLiteral("ORDERS"), QStringLiteral("TABLE"), QVariant{}, QStringLiteral("")}
    };
    QVector<QVector<QVariant>> fkRows = {
        {QStringLiteral("demo003"), QStringLiteral("ORDERS"), QStringLiteral("demo003"),
         QStringLiteral("CUSTOMERS"), QStringLiteral("FK_ORDERS_CUSTOMERS"), QStringLiteral(""),
         0, 1, 1, QStringLiteral("NO ACTION")}
    };

    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        executedSql.append(sql);
        QueryResult res;
        if (sql.contains(QLatin1String("all_objects"), Qt::CaseInsensitive)) {
            res.columns = QStringList{QStringLiteral("OBJECT_NAME"), QStringLiteral("OBJECT_TYPE"),
                                      QStringLiteral("OBJECT_ID"), QStringLiteral("QUESAIL_COMMENT")};
            res.rows = tableRows;
            return res;
        }
        if (sql.contains(QLatin1String("all_constraints"), Qt::CaseInsensitive)) {
            res.columns = QStringList{QStringLiteral("OWNER"), QStringLiteral("TABLE_NAME"),
                                      QStringLiteral("R_OWNER"), QStringLiteral("R_TABLE_NAME"),
                                      QStringLiteral("CONSTRAINT_NAME"), QStringLiteral("DEF"),
                                      QStringLiteral("DEFERRABLE"), QStringLiteral("ENABLED"),
                                      QStringLiteral("VALIDATED"), QStringLiteral("DELETE_RULE")};
            res.rows = fkRows;
            return res;
        }
        if (!failSubstring.isEmpty() && sql.contains(failSubstring, Qt::CaseInsensitive)) {
            ++matchCount;
            if (matchCount == failOnMatchNumber) {
                res.error = QStringLiteral("simulated failure on: %1").arg(sql);
                return res;
            }
        }
        return res;
    }

    QStringList tables() override {
        return QStringList{QStringLiteral("CUSTOMERS"), QStringLiteral("ORDERS")};
    }

    QString serverVersion() override { return QStringLiteral("DM Database Server 64 V8"); }
};

void assertValidDamengSql(const QString& sql) {
    sql::compiler::LanguageOptions options;
    options.extension = sql::compiler::SqlExtension::Dameng;
    const auto compiled = sql::compiler::compile(sql::compiler::Dialect::Oracle, sql.toStdString(), options);
    QVERIFY(compiled != nullptr);
    QStringList errors;
    for (const auto& d : compiled->diagnostics) {
        if (d.severity == sql::compiler::DiagnosticSeverity::Error)
            errors.append(QString::fromStdString(d.message));
    }
    QVERIFY2(errors.isEmpty(),
             qPrintable(QStringLiteral("DM8 SQL compiler rejected: %1\nErrors: %2").arg(sql, errors.join(QLatin1String("; ")))));
}

} // namespace

class BulkTableClearPolicyTest final : public QObject {
    Q_OBJECT

private slots:
    void allDatabaseKindsHaveConsistentPolicy() {
        for (const auto kind : allDatabaseKinds()) {
            const auto policy = tableClearPolicy(kind);
            if (policy.truncateFkStrategy == BulkTruncateFkStrategy::ExternalConstraintToggle ||
                policy.cycleDeleteStrategy == BulkCycleDeleteStrategy::ExternalConstraintToggle ||
                policy.cycleDeleteStrategy == BulkCycleDeleteStrategy::SqlServerNocheckInTx ||
                policy.cycleDeleteStrategy == BulkCycleDeleteStrategy::H2ReferentialIntegrity) {
                QVERIFY2(policy.constraintSyntax != BulkConstraintToggleSyntax::None,
                         qPrintable(databaseKindKey(kind)));
            }
        }
        QCOMPARE(tableClearPolicy(DatabaseKind::Dameng).constraintSyntax, BulkConstraintToggleSyntax::DamengSuffix);
        QCOMPARE(tableClearPolicy(DatabaseKind::Oracle).constraintSyntax, BulkConstraintToggleSyntax::OraclePrefix);
        QCOMPARE(tableClearPolicy(DatabaseKind::OceanBaseOracle).constraintSyntax, BulkConstraintToggleSyntax::OraclePrefix);
        QCOMPARE(tableClearPolicy(DatabaseKind::SQLServer).constraintSyntax, BulkConstraintToggleSyntax::SqlServerNocheck);
        QCOMPARE(tableClearPolicy(DatabaseKind::TiDB).truncateFkStrategy, BulkTruncateFkStrategy::SessionDisableFk);
        QCOMPARE(tableClearPolicy(DatabaseKind::CockroachDb).supportsMultiTableTruncate, true);
    }

    void damengTruncateAndDeleteSqlPassesDamengSqlCompiler() {
        const auto p = makeProfile(DatabaseKind::Dameng, QStringLiteral("demo003"));
        const auto customers = makeTable(QStringLiteral("demo003"), QStringLiteral("CUSTOMERS"));
        const auto orders = makeTable(QStringLiteral("demo003"), QStringLiteral("ORDERS"));

        BulkTableInventory inv;
        inv.tables = {customers, orders};
        BulkReference fk;
        fk.child = orders;
        fk.parent = customers;
        fk.name = QStringLiteral("FK_ORDERS_CUSTOMERS");
        fk.deferrable = false;
        fk.enabled = true;
        fk.validated = true;
        fk.deleteRule = ForeignKeyDeleteRule::NoAction;
        inv.references = {fk};
        inv.allReferences = inv.references;

        // 1. DELETE on non-cyclic parent-child does NOT toggle constraints at all.
        const auto delPlan = planBulkTables(p, inv, BulkTableAction::DeleteRows);
        QVERIFY2(delPlan.blockers.isEmpty(), qPrintable(delPlan.blockers.join('\n')));
        QVERIFY(delPlan.sessionExternalConstraints.isEmpty());
        QCOMPARE(delPlan.transaction, QStringLiteral("JDBC_TX"));
        QCOMPARE(delPlan.statements.size(), 2);
        QVERIFY(delPlan.statements.at(0).contains(QLatin1String("\"ORDERS\"")));
        QVERIFY(delPlan.statements.at(1).contains(QLatin1String("\"CUSTOMERS\"")));

        // 2. TRUNCATE emits valid DM8 suffix syntax (never Oracle prefix NOVALIDATE/VALIDATE before CONSTRAINT).
        const auto truncPlan = planBulkTables(p, inv, BulkTableAction::Truncate);
        QVERIFY2(truncPlan.blockers.isEmpty(), qPrintable(truncPlan.blockers.join('\n')));
        QVERIFY(truncPlan.recommendDeleteOverTruncate);
        QCOMPARE(truncPlan.sessionExternalConstraints.size(), 1);
        const auto& pair = truncPlan.sessionExternalConstraints.first();
        QCOMPARE(pair.first, QStringLiteral("ALTER TABLE \"demo003\".\"ORDERS\" DISABLE CONSTRAINT \"FK_ORDERS_CUSTOMERS\""));
        QCOMPARE(pair.second, QStringLiteral("ALTER TABLE \"demo003\".\"ORDERS\" ENABLE CONSTRAINT \"FK_ORDERS_CUSTOMERS\""));
        QVERIFY(!pair.first.contains(QLatin1String("NOVALIDATE CONSTRAINT")));
        QVERIFY(!pair.second.contains(QLatin1String("VALIDATE CONSTRAINT")));
        assertValidDamengSql(pair.first);
        assertValidDamengSql(pair.second);

        // 3. Unvalidated constraint restores with DM8 trailing NOVALIDATE.
        inv.references[0].validated = false;
        inv.allReferences = inv.references;
        const auto unvalPlan = planBulkTables(p, inv, BulkTableAction::Truncate);
        QCOMPARE(unvalPlan.sessionExternalConstraints.first().second,
                 QStringLiteral("ALTER TABLE \"demo003\".\"ORDERS\" ENABLE CONSTRAINT \"FK_ORDERS_CUSTOMERS\" NOVALIDATE"));
        assertValidDamengSql(unvalPlan.sessionExternalConstraints.first().second);
    }

    void selfReferenceAndCyclicFkAcrossEngines() {
        // MySQL & TiDB self-referencing DELETE disables SESSION FOREIGN_KEY_CHECKS.
        for (const auto kind : {DatabaseKind::MySQL, DatabaseKind::TiDB}) {
            const auto p = makeProfile(kind, QStringLiteral("app"));
            const auto emp = makeMysqlTable(QStringLiteral("app"), QStringLiteral("employees"));
            BulkTableInventory inv;
            inv.tables = {emp};
            BulkReference selfFk{emp, emp, QStringLiteral("fk_emp_mgr"), {}, false, true, true, ForeignKeyDeleteRule::SetNull};
            inv.references = {selfFk};
            const auto plan = planBulkTables(p, inv, BulkTableAction::DeleteRows);
            QVERIFY2(plan.blockers.isEmpty(), qPrintable(plan.blockers.join('\n')));
            QVERIFY(plan.beforeTransaction.contains(QStringLiteral("SET SESSION FOREIGN_KEY_CHECKS=0")));
            QVERIFY(plan.restore.contains(QStringLiteral("SET SESSION FOREIGN_KEY_CHECKS=1")));
            QCOMPARE(plan.selfReferenceWarnings.size(), 1);
        }

        // TiDB TRUNCATE with internal FK disables session FK checks.
        {
            const auto p = makeProfile(DatabaseKind::TiDB, QStringLiteral("app"));
            const auto parent = makeMysqlTable(QStringLiteral("app"), QStringLiteral("customers"));
            const auto child = makeMysqlTable(QStringLiteral("app"), QStringLiteral("orders"));
            BulkTableInventory inv;
            inv.tables = {parent, child};
            inv.references = {{child, parent, QStringLiteral("fk_orders_cust"), {}, false, true, true}};
            const auto plan = planBulkTables(p, inv, BulkTableAction::Truncate);
            QVERIFY2(plan.blockers.isEmpty(), qPrintable(plan.blockers.join('\n')));
            QVERIFY(plan.beforeTransaction.contains(QStringLiteral("SET SESSION FOREIGN_KEY_CHECKS=0")));
        }

        // SQLite self-referencing DELETE uses defer_foreign_keys=ON.
        {
            const auto p = makeProfile(DatabaseKind::SQLite, QStringLiteral("main"));
            const auto emp = makeTable(QStringLiteral("main"), QStringLiteral("employees"), QStringLiteral("main"));
            BulkTableInventory inv;
            inv.tables = {emp};
            inv.references = {{emp, emp, QStringLiteral("fk_0"), {}, true, true, true}};
            const auto plan = planBulkTables(p, inv, BulkTableAction::DeleteRows);
            QVERIFY2(plan.blockers.isEmpty(), qPrintable(plan.blockers.join('\n')));
            QVERIFY(plan.statements.contains(QStringLiteral("PRAGMA defer_foreign_keys=ON")));
        }

        // SQL Server TRUNCATE with FK blocks & recommends DELETE; self-ref DELETE uses NOCHECK/WITH CHECK CHECK.
        {
            const auto p = makeProfile(DatabaseKind::SQLServer, QStringLiteral("app"));
            const auto emp = makeTable(QStringLiteral("dbo"), QStringLiteral("employees"), QStringLiteral("app"));
            BulkTableInventory inv;
            inv.tables = {emp};
            inv.references = {{emp, emp, QStringLiteral("FK_EMP_MGR"), {}, false, true, true}};
            const auto truncPlan = planBulkTables(p, inv, BulkTableAction::Truncate);
            QVERIFY(!truncPlan.blockers.isEmpty());
            QVERIFY(truncPlan.recommendDeleteOverTruncate);
            const auto delPlan = planBulkTables(p, inv, BulkTableAction::DeleteRows);
            QVERIFY2(delPlan.blockers.isEmpty(), qPrintable(delPlan.blockers.join('\n')));
            QCOMPARE(delPlan.temporaryConstraints.size(), 1);
            QVERIFY(delPlan.temporaryConstraints.first().first.contains(QLatin1String("NOCHECK CONSTRAINT")));
            QVERIFY(delPlan.temporaryConstraints.first().second.contains(QLatin1String("WITH CHECK CHECK CONSTRAINT")));
        }

        // CockroachDB, PostgreSQL, openGauss emit multi-table TRUNCATE.
        for (const auto kind : {DatabaseKind::CockroachDb, DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss}) {
            const auto p = makeProfile(kind, QStringLiteral("app"));
            const auto parent = makeTable(QStringLiteral("public"), QStringLiteral("customers"), QStringLiteral("app"));
            const auto child = makeTable(QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("app"));
            BulkTableInventory inv;
            inv.tables = {parent, child};
            inv.references = {{child, parent, QStringLiteral("fk_orders_cust"), {}, false, true, true}};
            const auto plan = planBulkTables(p, inv, BulkTableAction::Truncate);
            QVERIFY2(plan.blockers.isEmpty(), qPrintable(plan.blockers.join('\n')));
            QCOMPARE(plan.statements.size(), 1);
            QVERIFY(plan.statements.first().startsWith(QLatin1String("TRUNCATE TABLE ")));
            QVERIFY(plan.statements.first().contains(QLatin1String("customers")));
            QVERIFY(plan.statements.first().contains(QLatin1String("orders")));
        }

        // Db2 / DuckDB / H2 / Firebird / HSQLDB / Derby / YashanDB block TRUNCATE with FK and recommend DELETE.
        for (const auto kind : {DatabaseKind::Db2, DatabaseKind::DuckDb, DatabaseKind::H2,
                                DatabaseKind::Firebird, DatabaseKind::HsqlDb, DatabaseKind::Derby,
                                DatabaseKind::YashanDb}) {
            const auto p = makeProfile(kind, QStringLiteral("app"));
            const auto parent = makeTable(QStringLiteral("APP"), QStringLiteral("CUSTOMERS"), QStringLiteral("app"));
            const auto child = makeTable(QStringLiteral("APP"), QStringLiteral("ORDERS"), QStringLiteral("app"));
            BulkTableInventory inv;
            inv.tables = {parent, child};
            inv.references = {{child, parent, QStringLiteral("FK_ORD_CUST"), {}, false, true, true}};
            const auto plan = planBulkTables(p, inv, BulkTableAction::Truncate);
            QVERIFY2(!plan.blockers.isEmpty(), qPrintable(databaseKindKey(kind)));
            QVERIFY2(plan.recommendDeleteOverTruncate, qPrintable(databaseKindKey(kind)));
        }
    }

    void externalReferencesBlockAndTransitiveExpansionResolves() {
        const auto p = makeProfile(DatabaseKind::Dameng, QStringLiteral("demo003"));
        const auto customers = makeTable(QStringLiteral("demo003"), QStringLiteral("CUSTOMERS"));
        const auto orders = makeTable(QStringLiteral("demo003"), QStringLiteral("ORDERS"));
        const auto items = makeTable(QStringLiteral("demo003"), QStringLiteral("ORDER_ITEMS"));

        BulkReference fk1{orders, customers, QStringLiteral("FK_ORDERS_CUSTOMERS"), {}, false, true, true,
                          ForeignKeyDeleteRule::Cascade, 1};
        BulkReference fk2{items, orders, QStringLiteral("FK_ITEMS_ORDERS"), {}, false, true, true,
                          ForeignKeyDeleteRule::Restrict, 0};

        BulkTableInventory inv;
        inv.tables = {customers};
        inv.allTables = {customers, orders, items};
        inv.references = {fk1};
        inv.allReferences = {fk1, fk2};

        const auto blocked = planBulkTables(p, inv, BulkTableAction::DeleteRows);
        QVERIFY(!blocked.blockers.isEmpty());
        QVERIFY(blocked.blockers.join('\n').contains(QStringLiteral("当前子表存在数据")));
        QCOMPARE(blocked.externalCascadeWarnings.size(), 1);
        QCOMPARE(blocked.externalBlockingChildren.size(), 2);

        const auto expanded = expandBulkTableInventoryWithReferencingChildren(inv, p.driver);
        QVERIFY(expanded.includeReferencingChildren);
        QCOMPARE(expanded.tables.size(), 3);

        const auto resolved = planBulkTables(p, expanded, BulkTableAction::DeleteRows);
        QVERIFY2(resolved.blockers.isEmpty(), qPrintable(resolved.blockers.join('\n')));
        QCOMPARE(resolved.statements.size(), 3);
        QVERIFY(resolved.statements.at(0).contains(QLatin1String("\"ORDER_ITEMS\"")));
        QVERIFY(resolved.statements.at(1).contains(QLatin1String("\"ORDERS\"")));
        QVERIFY(resolved.statements.at(2).contains(QLatin1String("\"CUSTOMERS\"")));
    }

    void executorOnlyRestoresSucceededExternalConstraints() {
        const auto p = makeProfile(DatabaseKind::Dameng, QStringLiteral("demo003"));
        CatalogNode scope;
        scope.kind = QStringLiteral("tables");
        scope.schema = QStringLiteral("demo003");
        const auto customers = makeTable(QStringLiteral("demo003"), QStringLiteral("CUSTOMERS"));
        const auto orders = makeTable(QStringLiteral("demo003"), QStringLiteral("ORDERS"));

        // Case A: first DISABLE fails -> ENABLE must NOT execute, uncertain must be false.
        {
            MockDamengBulkDb db;
            db.failSubstring = QStringLiteral("DISABLE CONSTRAINT");
            BulkTableInventory inv;
            inv.tables = {customers, orders};
            inv.references = {{orders, customers, QStringLiteral("FK_ORDERS_CUSTOMERS"), {}, false, true, true}};
            inv.allReferences = inv.references;
            const auto plan = planBulkTables(p, inv, BulkTableAction::Truncate);
            const auto result = executeBulkTablePlanWithDatabase(db, p, scope, plan, {cancellation(), {}});
            QVERIFY(!result.error.isEmpty());
            QVERIFY(!result.uncertain);
            QVERIFY(!result.error.contains(QStringLiteral("外键恢复失败")));
            for (const auto& sql : db.executedSql)
                QVERIFY2(!sql.contains(QLatin1String("ENABLE CONSTRAINT"), Qt::CaseInsensitive), qPrintable(sql));
        }

        // Case B: first DISABLE succeeds, second fails -> ONLY first constraint is restored.
        {
            MockDamengBulkDb db;
            const auto items = makeTable(QStringLiteral("demo003"), QStringLiteral("ORDER_ITEMS"));
            db.tableRows.append({QStringLiteral("ORDER_ITEMS"), QStringLiteral("TABLE"), QVariant{}, QStringLiteral("")});
            db.fkRows.append({QStringLiteral("demo003"), QStringLiteral("ORDER_ITEMS"), QStringLiteral("demo003"),
                              QStringLiteral("ORDERS"), QStringLiteral("FK_ITEMS_ORDERS"), QStringLiteral(""),
                              0, 1, 1, QStringLiteral("NO ACTION")});
            db.failSubstring = QStringLiteral("DISABLE CONSTRAINT");
            db.failOnMatchNumber = 2;

            BulkTableInventory inv;
            inv.tables = {customers, orders, items};
            inv.references = {
                {orders, customers, QStringLiteral("FK_ORDERS_CUSTOMERS"), {}, false, true, true},
                {items, orders, QStringLiteral("FK_ITEMS_ORDERS"), {}, false, true, true}
            };
            inv.allReferences = inv.references;
            const auto plan = planBulkTables(p, inv, BulkTableAction::Truncate);
            QCOMPARE(plan.sessionExternalConstraints.size(), 2);

            const auto result = executeBulkTablePlanWithDatabase(db, p, scope, plan, {cancellation(), {}});
            QVERIFY(!result.error.isEmpty());
            QVERIFY(result.uncertain);
            QStringList enables;
            for (const auto& sql : db.executedSql) {
                if (sql.contains(QLatin1String("ENABLE CONSTRAINT"), Qt::CaseInsensitive))
                    enables.append(sql);
            }
            QCOMPARE(enables.size(), 1);
            QCOMPARE(enables.first(), plan.sessionExternalConstraints.first().second);
        }

        // Case C: all steps succeed -> DISABLE -> TRUNCATE -> ENABLE in exact order.
        {
            MockDamengBulkDb db;
            BulkTableInventory inv;
            inv.tables = {customers, orders};
            inv.references = {{orders, customers, QStringLiteral("FK_ORDERS_CUSTOMERS"), {}, false, true, true}};
            inv.allReferences = inv.references;
            const auto plan = planBulkTables(p, inv, BulkTableAction::Truncate);
            const auto result = executeBulkTablePlanWithDatabase(db, p, scope, plan, {cancellation(), {}});
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
            QCOMPARE(result.completed.size(), 2);
            int disableIdx = -1, truncateIdx = -1, enableIdx = -1;
            for (int i = 0; i < db.executedSql.size(); ++i) {
                if (db.executedSql.at(i).contains(QLatin1String("DISABLE CONSTRAINT"))) disableIdx = i;
                if (truncateIdx < 0 && db.executedSql.at(i).contains(QLatin1String("TRUNCATE TABLE"))) truncateIdx = i;
                if (db.executedSql.at(i).contains(QLatin1String("ENABLE CONSTRAINT"))) enableIdx = i;
            }
            QVERIFY(disableIdx >= 0 && truncateIdx > disableIdx && enableIdx > truncateIdx);
        }
    }

    void parseDeleteRuleHandlesAllDialects() {
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("CASCADE")), ForeignKeyDeleteRule::Cascade);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("c")), ForeignKeyDeleteRule::Cascade);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("0")), ForeignKeyDeleteRule::Cascade);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("RESTRICT")), ForeignKeyDeleteRule::Restrict);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("r")), ForeignKeyDeleteRule::Restrict);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("1")), ForeignKeyDeleteRule::Restrict);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("SET NULL")), ForeignKeyDeleteRule::SetNull);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("SET_NULL")), ForeignKeyDeleteRule::SetNull);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("n")), ForeignKeyDeleteRule::SetNull);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("2")), ForeignKeyDeleteRule::SetNull);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("SET DEFAULT")), ForeignKeyDeleteRule::SetDefault);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("d")), ForeignKeyDeleteRule::SetDefault);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("4")), ForeignKeyDeleteRule::SetDefault);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("NO ACTION")), ForeignKeyDeleteRule::NoAction);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("a")), ForeignKeyDeleteRule::NoAction);
        QCOMPARE(parseForeignKeyDeleteRule(QStringLiteral("3")), ForeignKeyDeleteRule::NoAction);
    }
};

QTEST_MAIN(BulkTableClearPolicyTest)
#include "bulk_table_clear_policy_test.moc"
