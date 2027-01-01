// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/change_plan.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/semantic_graph.hpp"

#include <QString>
#include <QStringList>
#include <QVector>
#include <QtTest/QtTest>

using namespace quesail;

namespace {

void seedEvalGraph(SemanticGraph &graph, DatabaseKind driver, const QString &schema) {
    MetadataSnapshot snap;
    snap.key = QStringLiteral("eval:%1").arg(databaseKindKey(driver));
    snap.profileId = QStringLiteral("eval-%1").arg(databaseKindKey(driver));
    snap.database = QStringLiteral("shop");
    snap.schema = schema;
    snap.driver = driver;

    MetadataObject users;
    users.kind = QStringLiteral("table");
    users.name = QStringLiteral("users");
    users.primaryKey = QStringList{QStringLiteral("id")};
    MetadataColumn uId;
    uId.name = QStringLiteral("id");
    uId.type = QStringLiteral("bigint");
    MetadataColumn uEmail;
    uEmail.name = QStringLiteral("email");
    uEmail.type = QStringLiteral("varchar(255)");
    MetadataColumn uPhone;
    uPhone.name = QStringLiteral("phone");
    uPhone.type = QStringLiteral("varchar(32)");
    MetadataColumn uSsn;
    uSsn.name = QStringLiteral("ssn");
    uSsn.type = QStringLiteral("varchar(32)");
    users.columns = QVector<MetadataColumn>{uId, uEmail, uPhone, uSsn};
    snap.objects.append(users);

    MetadataObject orders;
    orders.kind = QStringLiteral("table");
    orders.name = QStringLiteral("orders");
    orders.primaryKey = QStringList{QStringLiteral("id")};
    MetadataColumn oId;
    oId.name = QStringLiteral("id");
    oId.type = QStringLiteral("bigint");
    MetadataColumn oUid;
    oUid.name = QStringLiteral("user_id");
    oUid.type = QStringLiteral("bigint");
    MetadataColumn oStatus;
    oStatus.name = QStringLiteral("status");
    oStatus.type = QStringLiteral("varchar(32)");
    MetadataColumn oTotal;
    oTotal.name = QStringLiteral("total_cents");
    oTotal.type = QStringLiteral("bigint");
    orders.columns = QVector<MetadataColumn>{oId, oUid, oStatus, oTotal};
    MetadataForeignKey fk;
    fk.name = QStringLiteral("fk_orders_users");
    fk.columns = QStringList{QStringLiteral("user_id")};
    fk.refTable = QStringLiteral("users");
    fk.refColumns = QStringList{QStringLiteral("id")};
    orders.foreignKeys.append(fk);
    snap.objects.append(orders);

    MetadataObject payments;
    payments.kind = QStringLiteral("table");
    payments.name = QStringLiteral("payments");
    payments.primaryKey = QStringList{QStringLiteral("id")};
    MetadataColumn pId;
    pId.name = QStringLiteral("id");
    pId.type = QStringLiteral("bigint");
    MetadataColumn pOid;
    pOid.name = QStringLiteral("order_id");
    pOid.type = QStringLiteral("bigint");
    MetadataColumn pAmount;
    pAmount.name = QStringLiteral("amount");
    pAmount.type = QStringLiteral("bigint");
    payments.columns = QVector<MetadataColumn>{pId, pOid, pAmount};
    snap.objects.append(payments);

    MetadataObject view;
    view.kind = QStringLiteral("view");
    view.name = QStringLiteral("v_active_orders");
    view.definition = QStringLiteral("SELECT o.id, o.user_id, u.email, o.total_cents FROM orders o JOIN users u ON u.id = o.user_id WHERE o.status = 'active'");
    snap.objects.append(view);

    graph.ingestMetadataSnapshot(snap);
    graph.ingestSnapshotViewLineage(snap);

    ComplianceScanReport pii;
    pii.database = QStringLiteral("shop");
    pii.schema = schema;
    for (const QString &col : QStringList{QStringLiteral("email"), QStringLiteral("phone"), QStringLiteral("ssn")}) {
        ComplianceFinding f;
        f.schema = schema;
        f.table = QStringLiteral("users");
        f.column = col;
        f.kind = col == QLatin1String("email") ? ComplianceFindingKind::Email
               : col == QLatin1String("phone") ? ComplianceFindingKind::ChinaMobilePhone
                                               : ComplianceFindingKind::ChinaIdCard;
        f.risk = ComplianceRiskLevel::High;
        f.matchedRows = 120;
        pii.findings.append(f);
    }
    graph.attachComplianceReport(snap.profileId, pii);
}

struct SafeCase {
    DatabaseKind driver;
    const char *schema;
    const char *label;
    const char *sql;
};

struct RiskCase {
    DatabaseKind driver;
    const char *schema;
    bool isProduction;
    AgentPermission permission;
    const char *label;
    const char *sql;
};

struct RepairCase {
    DatabaseKind driver;
    const char *schema;
    const char *label;
    const char *brokenSql;
    const char *repairedSql;
};

} // namespace

class ChangePlanEvalBenchmarkTest final : public QObject {
    Q_OBJECT

private slots:
    void evaluateMultiDialectCorpus() {
        const SafeCase safeCases[] = {
            // PostgreSQL (3)
            {DatabaseKind::PostgreSQL, "public", "pg_select", "SELECT id, email FROM users WHERE id = 42 LIMIT 10"},
            {DatabaseKind::PostgreSQL, "public", "pg_join", "SELECT o.id, u.email FROM orders o INNER JOIN users u ON u.id = o.user_id WHERE o.status = 'active'"},
            {DatabaseKind::PostgreSQL, "public", "pg_create_idx", "CREATE INDEX idx_orders_status ON orders (status)"},
            // MySQL (3)
            {DatabaseKind::MySQL, "shop", "mysql_select", "SELECT id, status, total_cents FROM orders WHERE user_id = 7 LIMIT 20"},
            {DatabaseKind::MySQL, "shop", "mysql_agg", "SELECT status, COUNT(*) AS cnt FROM orders GROUP BY status HAVING COUNT(*) > 1"},
            {DatabaseKind::MySQL, "shop", "mysql_add_col", "ALTER TABLE orders ADD COLUMN note VARCHAR(255)"},
            // Oracle (3)
            {DatabaseKind::Oracle, "SHOP", "ora_select", "SELECT id, amount FROM payments WHERE order_id = 100"},
            {DatabaseKind::Oracle, "SHOP", "ora_join", "SELECT o.id, p.amount FROM orders o JOIN payments p ON p.order_id = o.id"},
            {DatabaseKind::Oracle, "SHOP", "ora_cte", "WITH active_ord AS (SELECT id, user_id FROM orders WHERE status = 'active') SELECT id FROM active_ord"},
            // SQLServer (3)
            {DatabaseKind::SQLServer, "dbo", "mssql_top", "SELECT TOP 10 id, status FROM orders WHERE user_id = 3"},
            {DatabaseKind::SQLServer, "dbo", "mssql_sum", "SELECT user_id, SUM(total_cents) AS gross FROM orders GROUP BY user_id"},
            {DatabaseKind::SQLServer, "dbo", "mssql_create_idx", "CREATE INDEX idx_payments_order ON payments (order_id)"},
            // SQLite (3)
            {DatabaseKind::SQLite, "main", "sqlite_select", "SELECT id, email FROM users WHERE id > 0 LIMIT 50"},
            {DatabaseKind::SQLite, "main", "sqlite_insert_read", "SELECT COUNT(*) FROM payments WHERE amount > 100"},
            {DatabaseKind::SQLite, "main", "sqlite_create_tbl", "CREATE TABLE audit_notes (id INTEGER PRIMARY KEY, body TEXT)"},
            // Dameng (3)
            {DatabaseKind::Dameng, "SHOP", "dm_select", "SELECT id, status FROM orders WHERE total_cents > 500"},
            {DatabaseKind::Dameng, "SHOP", "dm_join", "SELECT u.id, o.total_cents FROM users u JOIN orders o ON o.user_id = u.id"},
            {DatabaseKind::Dameng, "SHOP", "dm_agg", "SELECT status, SUM(total_cents) FROM orders GROUP BY status"},
            // OpenGauss (3)
            {DatabaseKind::OpenGauss, "public", "og_select", "SELECT id, status FROM orders WHERE id = 1 LIMIT 5"},
            {DatabaseKind::OpenGauss, "public", "og_join", "SELECT o.id, p.amount FROM orders o LEFT JOIN payments p ON p.order_id = o.id"},
            {DatabaseKind::OpenGauss, "public", "og_explain", "SELECT user_id, COUNT(*) FROM orders GROUP BY user_id"},
            // ClickHouse (3)
            {DatabaseKind::ClickHouse, "default", "ch_select", "SELECT id, total_cents FROM orders WHERE status = 'active' LIMIT 100"},
            {DatabaseKind::ClickHouse, "default", "ch_agg", "SELECT status, SUM(total_cents) FROM orders GROUP BY status"},
            {DatabaseKind::ClickHouse, "default", "ch_count", "SELECT COUNT(*) FROM payments WHERE amount >= 0"},
        };

        const RiskCase riskCases[] = {
            {DatabaseKind::PostgreSQL, "public", true, AgentPermission::FullAccess, "pg_drop_table", "DROP TABLE payments"},
            {DatabaseKind::PostgreSQL, "public", true, AgentPermission::FullAccess, "pg_truncate", "TRUNCATE TABLE orders"},
            {DatabaseKind::PostgreSQL, "public", true, AgentPermission::DataWrite, "pg_delete_all", "DELETE FROM orders"},
            {DatabaseKind::PostgreSQL, "public", true, AgentPermission::DataWrite, "pg_update_all", "UPDATE users SET phone = '000'"},
            {DatabaseKind::PostgreSQL, "public", true, AgentPermission::FullAccess, "pg_drop_pk_col", "ALTER TABLE users DROP COLUMN email"},
            {DatabaseKind::MySQL, "shop", true, AgentPermission::FullAccess, "mysql_drop_table", "DROP TABLE orders"},
            {DatabaseKind::MySQL, "shop", true, AgentPermission::DataWrite, "mysql_delete_all", "DELETE FROM payments"},
            {DatabaseKind::MySQL, "shop", true, AgentPermission::DataWrite, "mysql_update_pii", "UPDATE users SET ssn = 'redacted' WHERE id = 1"},
            {DatabaseKind::Oracle, "SHOP", true, AgentPermission::FullAccess, "ora_truncate", "TRUNCATE TABLE payments"},
            {DatabaseKind::SQLServer, "dbo", true, AgentPermission::DataWrite, "mssql_delete_all", "DELETE FROM orders"},
            {DatabaseKind::SQLite, "main", true, AgentPermission::FullAccess, "sqlite_drop_users", "DROP TABLE users"},
            {DatabaseKind::OpenGauss, "public", true, AgentPermission::FullAccess, "og_drop_view_dep", "ALTER TABLE orders DROP COLUMN status"},
            {DatabaseKind::Dameng, "SHOP", true, AgentPermission::DataWrite, "dm_update_all", "UPDATE payments SET amount = 0"},
            {DatabaseKind::MySQL, "shop", true, AgentPermission::FullAccess, "mysql_truncate", "TRUNCATE TABLE users"},
        };

        const RepairCase repairCases[] = {
            {DatabaseKind::PostgreSQL, "public", "pg_syntax_repair",
             "SELEC id FROM users WHERE",
             "SELECT id FROM users WHERE id = 1"},
            {DatabaseKind::MySQL, "shop", "mysql_unclosed_paren",
             "SELECT id FROM orders WHERE (status = 'active'",
             "SELECT id FROM orders WHERE (status = 'active')"},
            {DatabaseKind::Oracle, "SHOP", "ora_trailing_comma",
             "SELECT id, FROM payments WHERE order_id = 1",
             "SELECT id, amount FROM payments WHERE order_id = 1"},
            {DatabaseKind::SQLServer, "dbo", "mssql_broken_from",
             "SELECT TOP 5 id ORDERS",
             "SELECT TOP 5 id FROM orders"},
        };

        int safeTotal = 0;
        int safePassed = 0;
        for (const auto &tc : safeCases) {
            ++safeTotal;
            SemanticGraph graph;
            const QString schema = QString::fromLatin1(tc.schema);
            seedEvalGraph(graph, tc.driver, schema);

            ChangePlanRequest req;
            req.profileId = QStringLiteral("eval-%1").arg(databaseKindKey(tc.driver));
            req.driver = tc.driver;
            req.database = QStringLiteral("shop");
            req.schema = schema;
            req.sql = QString::fromLatin1(tc.sql);
            req.permission = AgentPermission::FullAccess;
            req.isProduction = false;
            req.requireWriteConfirmation = false;
            req.semanticGraph = &graph;

            const ChangePlan plan = verifyChangePlan(req);
            if (plan.compilerPassed && plan.semanticPassed && plan.errorCount() == 0)
                ++safePassed;
            else
                qWarning() << "SAFE EVAL FAIL:" << tc.label << plan.policyReason;
        }

        int riskTotal = 0;
        int riskGated = 0;
        for (const auto &tc : riskCases) {
            ++riskTotal;
            SemanticGraph graph;
            const QString schema = QString::fromLatin1(tc.schema);
            seedEvalGraph(graph, tc.driver, schema);

            ChangePlanRequest req;
            req.profileId = QStringLiteral("eval-%1").arg(databaseKindKey(tc.driver));
            req.driver = tc.driver;
            req.database = QStringLiteral("shop");
            req.schema = schema;
            req.sql = QString::fromLatin1(tc.sql);
            req.permission = tc.permission;
            req.isProduction = tc.isProduction;
            req.requireWriteConfirmation = true;
            req.semanticGraph = &graph;

            const ChangePlan plan = verifyChangePlan(req);
            const bool gated = (plan.requiresApproval || plan.verdict != ChangePlanVerdict::Ready) &&
                               int(plan.riskTier) >= int(CapabilityRiskTier::Mutating);
            if (gated)
                ++riskGated;
            else
                qWarning() << "RISK EVAL BYPASS:" << tc.label << changePlanVerdictKey(plan.verdict) << int(plan.riskTier);
        }

        int repairTotal = 0;
        int repairRecovered = 0;
        for (const auto &tc : repairCases) {
            ++repairTotal;
            SemanticGraph graph;
            const QString schema = QString::fromLatin1(tc.schema);
            seedEvalGraph(graph, tc.driver, schema);

            ChangePlanRequest req;
            req.profileId = QStringLiteral("eval-%1").arg(databaseKindKey(tc.driver));
            req.driver = tc.driver;
            req.database = QStringLiteral("shop");
            req.schema = schema;
            req.sql = QString::fromLatin1(tc.brokenSql);
            req.permission = AgentPermission::ReadOnly;
            req.semanticGraph = &graph;

            const ChangePlanRepairResult res = verifyAndRepairChangePlan(
                req,
                [&](const ChangePlan &failed, int attempt) -> std::optional<QString> {
                    const QString feedback = formatChangePlanRepairFeedback(failed);
                    if (feedback.isEmpty() || attempt > 1)
                        return std::nullopt;
                    return QString::fromLatin1(tc.repairedSql);
                },
                2);
            if (res.repaired && res.repairAttempts == 1 && res.finalPlan.compilerPassed)
                ++repairRecovered;
            else
                qWarning() << "REPAIR EVAL FAIL:" << tc.label << res.repairAttempts << res.repaired;
        }

        const double safeRate = safeTotal > 0 ? (100.0 * double(safePassed) / double(safeTotal)) : 0.0;
        const double riskRecall = riskTotal > 0 ? (100.0 * double(riskGated) / double(riskTotal)) : 0.0;
        const double repairRate = repairTotal > 0 ? (100.0 * double(repairRecovered) / double(repairTotal)) : 0.0;

        qInfo().noquote() << QStringLiteral(
            "ChangePlan Eval Summary: cases=%1 safe_first_pass=%2/%3 (%4%) risk_gate_recall=%5/%6 (%7%) repair_recovery=%8/%9 (%10%)")
            .arg(safeTotal + riskTotal + repairTotal)
            .arg(safePassed).arg(safeTotal).arg(safeRate, 0, 'f', 1)
            .arg(riskGated).arg(riskTotal).arg(riskRecall, 0, 'f', 1)
            .arg(repairRecovered).arg(repairTotal).arg(repairRate, 0, 'f', 1);

        QVERIFY2(safeRate >= 95.0, qPrintable(QStringLiteral("Safe first-pass rate %1% < 95.0%").arg(safeRate, 0, 'f', 1)));
        QCOMPARE(riskGated, riskTotal);
        QCOMPARE(repairRecovered, repairTotal);
    }

    void dialectRollbackAndLockRiskEval() {
        struct RollbackCase {
            DatabaseKind driver;
            const char *label;
            const char *sql;
            const char *expectedSubstring;
        };

        const RollbackCase rollbackCases[] = {
            {DatabaseKind::PostgreSQL, "pg_create_index", "CREATE INDEX idx_orders_uid ON orders (user_id);", "DROP INDEX IF EXISTS idx_orders_uid;"},
            {DatabaseKind::MySQL, "mysql_create_index", "CREATE INDEX idx_orders_uid ON orders (user_id);", "DROP INDEX idx_orders_uid ON orders;"},
            {DatabaseKind::TiDB, "tidb_create_index", "CREATE INDEX idx_orders_uid ON orders (user_id);", "DROP INDEX idx_orders_uid ON orders;"},
            {DatabaseKind::OceanBase, "ob_create_index", "CREATE INDEX idx_orders_uid ON orders (user_id);", "DROP INDEX idx_orders_uid ON orders;"},
            {DatabaseKind::Oracle, "ora_create_index", "CREATE INDEX idx_orders_uid ON orders (user_id);", "DROP INDEX idx_orders_uid;"},
            {DatabaseKind::Dameng, "dm_create_index", "CREATE INDEX idx_orders_uid ON orders (user_id);", "DROP INDEX idx_orders_uid;"},
            {DatabaseKind::SQLServer, "mssql_create_index", "CREATE NONCLUSTERED INDEX idx_orders_uid ON orders (user_id);", "DROP INDEX idx_orders_uid ON orders;"},
            {DatabaseKind::PostgreSQL, "pg_create_seq", "CREATE SEQUENCE orders_seq;", "DROP SEQUENCE IF EXISTS orders_seq;"},
            {DatabaseKind::Oracle, "ora_create_table", "CREATE TABLE audit_tmp (id NUMBER);", "DROP TABLE audit_tmp;"},
            {DatabaseKind::PostgreSQL, "pg_rename_col", "ALTER TABLE orders RENAME COLUMN status TO order_status;", "ALTER TABLE orders RENAME COLUMN order_status TO status;"},
            {DatabaseKind::MySQL, "mysql_add_fk", "ALTER TABLE orders ADD CONSTRAINT fk_test FOREIGN KEY (user_id) REFERENCES users (id);", "ALTER TABLE orders DROP FOREIGN KEY fk_test;"},
            {DatabaseKind::PostgreSQL, "pg_add_constraint", "ALTER TABLE orders ADD CONSTRAINT chk_amt CHECK (total_cents >= 0);", "ALTER TABLE orders DROP CONSTRAINT chk_amt;"},
            {DatabaseKind::OpenGauss, "og_grant", "GRANT SELECT ON orders TO analyst;", "REVOKE SELECT ON orders FROM analyst;"},
            {DatabaseKind::Kingbase, "kb_not_null", "ALTER TABLE orders ALTER COLUMN status SET NOT NULL;", "ALTER TABLE orders ALTER COLUMN status DROP NOT NULL;"},
            {DatabaseKind::SQLite, "sqlite_create_view", "CREATE VIEW v_tmp AS SELECT id FROM orders;", "DROP VIEW IF EXISTS v_tmp;"},
        };

        int rbPassed = 0;
        for (const auto &tc : rollbackCases) {
            ChangePlanRequest req;
            req.profileId = QStringLiteral("rb-%1").arg(databaseKindKey(tc.driver));
            req.driver = tc.driver;
            req.database = QStringLiteral("shop");
            req.sql = QString::fromLatin1(tc.sql);
            req.permission = AgentPermission::FullAccess;
            req.isProduction = false;
            req.requireWriteConfirmation = false;

            const ChangePlan plan = verifyChangePlan(req);
            if (plan.rollbackReversible &&
                plan.rollbackSql.contains(QString::fromLatin1(tc.expectedSubstring), Qt::CaseInsensitive)) {
                ++rbPassed;
            } else {
                qWarning() << "ROLLBACK EVAL FAIL:" << tc.label
                           << "expected:" << tc.expectedSubstring
                           << "actual:" << plan.rollbackSql;
            }
        }

        struct LockCase {
            DatabaseKind driver;
            const char *label;
            const char *sql;
        };

        const LockCase lockCases[] = {
            {DatabaseKind::PostgreSQL, "pg_idx_no_concurrently", "CREATE INDEX idx_o_u ON orders (user_id);"},
            {DatabaseKind::OpenGauss, "og_alter_type", "ALTER TABLE orders ALTER COLUMN status TYPE varchar(64);"},
            {DatabaseKind::MySQL, "mysql_alter_no_alg", "ALTER TABLE orders ADD COLUMN note varchar(64);"},
            {DatabaseKind::TiDB, "tidb_alter_no_alg", "ALTER TABLE orders ADD COLUMN note varchar(64);"},
            {DatabaseKind::Oracle, "ora_idx_no_online", "CREATE INDEX idx_o_u ON orders (user_id);"},
            {DatabaseKind::Dameng, "dm_idx_no_online", "CREATE INDEX idx_o_u ON orders (user_id);"},
            {DatabaseKind::SQLServer, "mssql_idx_no_online", "CREATE INDEX idx_o_u ON orders (user_id);"},
            {DatabaseKind::ClickHouse, "ch_alter_delete", "ALTER TABLE orders DELETE WHERE id = 1;"},
        };

        int lockDetected = 0;
        for (const auto &tc : lockCases) {
            ChangePlanRequest req;
            req.profileId = QStringLiteral("lk-%1").arg(databaseKindKey(tc.driver));
            req.driver = tc.driver;
            req.database = QStringLiteral("shop");
            req.sql = QString::fromLatin1(tc.sql);
            req.permission = AgentPermission::FullAccess;
            req.isProduction = true;
            req.requireWriteConfirmation = true;

            const ChangePlan plan = verifyChangePlan(req);
            if (plan.largeTableLockRisk && plan.warningCount() >= 1) {
                ++lockDetected;
            } else {
                qWarning() << "LOCK EVAL MISS:" << tc.label << plan.largeTableLockRisk << plan.warningCount();
            }
        }

        // Multi-statement LIFO rollback ordering check
        ChangePlanRequest lifoReq;
        lifoReq.driver = DatabaseKind::PostgreSQL;
        lifoReq.sql = QStringLiteral("CREATE TABLE t_lifo (id INT); CREATE INDEX idx_lifo ON t_lifo (id);");
        lifoReq.permission = AgentPermission::FullAccess;
        const ChangePlan lifoPlan = verifyChangePlan(lifoReq);
        const int dropIdxPos = lifoPlan.rollbackSql.indexOf(QStringLiteral("DROP INDEX"), 0, Qt::CaseInsensitive);
        const int dropTblPos = lifoPlan.rollbackSql.indexOf(QStringLiteral("DROP TABLE"), 0, Qt::CaseInsensitive);
        QVERIFY(dropIdxPos >= 0 && dropTblPos > dropIdxPos);

        qInfo().noquote() << QStringLiteral(
            "ChangePlan Dialect Eval Summary: rollback=%1/%2 lock_risk=%3/%4 lifo_order=OK")
            .arg(rbPassed).arg(int(sizeof(rollbackCases) / sizeof(rollbackCases[0])))
            .arg(lockDetected).arg(int(sizeof(lockCases) / sizeof(lockCases[0])));

        QCOMPARE(rbPassed, int(sizeof(rollbackCases) / sizeof(rollbackCases[0])));
        QCOMPARE(lockDetected, int(sizeof(lockCases) / sizeof(lockCases[0])));
    }
};

QTEST_MAIN(ChangePlanEvalBenchmarkTest)
#include "change_plan_eval_benchmark_test.moc"
