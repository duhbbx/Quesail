// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_governance_page.hpp"
#include "quesail/doris_governance.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QtTest/QtTest>

#include <functional>
#include <stdexcept>

using namespace quesail;

class DorisGovernanceTest final : public QObject {
    Q_OBJECT

private slots:
    void workloadGroupSqlAndParser() {
        QCOMPARE(buildDorisShowWorkloadGroupsSql(), QStringLiteral("SHOW WORKLOAD GROUPS;"));

        DorisWorkloadGroupSpec spec;
        spec.name = QStringLiteral("bi`group");
        spec.cpuShare = 20;
        spec.memoryLimit = QStringLiteral("35%");
        spec.enableMemoryOvercommit = true;
        spec.maxConcurrency = 16;
        spec.maxQueueSize = 32;
        spec.queueTimeoutMs = 5000;
        spec.cpuHardLimit = QStringLiteral("60%");
        spec.scanThreadNum = 8;
        spec.tag = QStringLiteral("prod\"analytics");

        const QString createSql = buildDorisCreateWorkloadGroupSql(spec, true);
        QVERIFY(createSql.contains(QStringLiteral("CREATE WORKLOAD GROUP IF NOT EXISTS `bi``group`")));
        QVERIFY(createSql.contains(QStringLiteral("\"cpu_share\" = \"20\"")));
        QVERIFY(createSql.contains(QStringLiteral("\"memory_limit\" = \"35%\"")));
        QVERIFY(createSql.contains(QStringLiteral("\"enable_memory_overcommit\" = \"true\"")));
        QVERIFY(createSql.contains(QStringLiteral("\"max_concurrency\" = \"16\"")));
        QVERIFY(createSql.contains(QStringLiteral("\"max_queue_size\" = \"32\"")));
        QVERIFY(createSql.contains(QStringLiteral("\"queue_timeout\" = \"5000\"")));
        QVERIFY(createSql.contains(QStringLiteral("\"cpu_hard_limit\" = \"60%\"")));
        QVERIFY(createSql.contains(QStringLiteral("\"scan_thread_num\" = \"8\"")));
        QVERIFY(createSql.contains(QStringLiteral("\"tag\" = \"prod\\\"analytics\"")));

        const QString createNoGuard = buildDorisCreateWorkloadGroupSql(spec, false);
        QVERIFY(createNoGuard.startsWith(QStringLiteral("CREATE WORKLOAD GROUP `bi``group`")));

        spec.enableMemoryOvercommit = false;
        const QString alterSql = buildDorisAlterWorkloadGroupSql(spec);
        QVERIFY(alterSql.startsWith(QStringLiteral("ALTER WORKLOAD GROUP `bi``group`")));
        QVERIFY(alterSql.contains(QStringLiteral("\"enable_memory_overcommit\" = \"false\"")));

        QCOMPARE(buildDorisDropWorkloadGroupSql(QStringLiteral("bi_group"), true),
                 QStringLiteral("DROP WORKLOAD GROUP IF EXISTS `bi_group`;"));
        QCOMPARE(buildDorisDropWorkloadGroupSql(QStringLiteral("bi_group"), false),
                 QStringLiteral("DROP WORKLOAD GROUP `bi_group`;"));

        // Parser
        QueryResult qr;
        qr.columns = QStringList{
            QStringLiteral("Id"),
            QStringLiteral("Name"),
            QStringLiteral("cpu_share"),
            QStringLiteral("memory_limit"),
            QStringLiteral("enable_memory_overcommit"),
            QStringLiteral("max_concurrency"),
            QStringLiteral("max_queue_size"),
            QStringLiteral("queue_timeout"),
            QStringLiteral("cpu_hard_limit"),
            QStringLiteral("scan_thread_num"),
            QStringLiteral("tag")};
        qr.rows.append(QVector<QVariant>{
            QStringLiteral("1001"), QStringLiteral("bi_group"), QStringLiteral("20"),
            QStringLiteral("35%"), QStringLiteral("true"), QStringLiteral("16"),
            QStringLiteral("32"), QStringLiteral("5000"), QStringLiteral("60%"),
            QStringLiteral("8"), QStringLiteral("bi")});

        const auto parsed = parseDorisWorkloadGroups(qr);
        QCOMPARE(int(parsed.size()), 1);
        QCOMPARE(parsed.at(0).id, QStringLiteral("1001"));
        QCOMPARE(parsed.at(0).name, QStringLiteral("bi_group"));
        QCOMPARE(parsed.at(0).cpuShare, QStringLiteral("20"));
        QCOMPARE(parsed.at(0).memoryLimit, QStringLiteral("35%"));
        QVERIFY(parsed.at(0).enableMemoryOvercommit);
        QCOMPARE(parsed.at(0).maxConcurrency, QStringLiteral("16"));
        QCOMPARE(parsed.at(0).maxQueueSize, QStringLiteral("32"));
        QCOMPARE(parsed.at(0).queueTimeoutMs, QStringLiteral("5000"));
        QCOMPARE(parsed.at(0).cpuHardLimit, QStringLiteral("60%"));
        QCOMPARE(parsed.at(0).scanThreadNum, QStringLiteral("8"));
        QCOMPARE(parsed.at(0).tag, QStringLiteral("bi"));
    }

    void workloadPolicySqlAndParser() {
        QCOMPARE(buildDorisShowWorkloadPoliciesSql(),
                 QStringLiteral("SHOW WORKLOAD SCHED POLICIES;"));

        DorisWorkloadPolicySpec spec;
        spec.name = QStringLiteral("kill_slow");
        spec.conditions = QStringLiteral("query_time > 30000");
        spec.actions = QStringLiteral("cancel_query");
        spec.priority = 10;
        spec.enabled = true;
        spec.workloadGroup = QStringLiteral("normal");

        const QString sql = buildDorisCreateWorkloadPolicySql(spec, true);
        QVERIFY(sql.contains(QStringLiteral("CREATE WORKLOAD SCHED POLICY IF NOT EXISTS `kill_slow`")));
        QVERIFY(sql.contains(QStringLiteral("CONDITIONS(query_time > 30000)")));
        QVERIFY(sql.contains(QStringLiteral("ACTIONS(cancel_query)")));
        QVERIFY(sql.contains(QStringLiteral("\"enabled\" = \"true\"")));
        QVERIFY(sql.contains(QStringLiteral("\"priority\" = \"10\"")));
        QVERIFY(sql.contains(QStringLiteral("\"workload_group\" = \"normal\"")));

        QCOMPARE(buildDorisDropWorkloadPolicySql(QStringLiteral("kill_slow"), true),
                 QStringLiteral("DROP WORKLOAD SCHED POLICY IF EXISTS `kill_slow`;"));
        QCOMPARE(buildDorisDropWorkloadPolicySql(QStringLiteral("kill_slow"), false),
                 QStringLiteral("DROP WORKLOAD SCHED POLICY `kill_slow`;"));

        QueryResult qr;
        qr.columns = QStringList{
            QStringLiteral("Id"), QStringLiteral("Name"), QStringLiteral("Condition"),
            QStringLiteral("Action"), QStringLiteral("Priority"), QStringLiteral("Enabled"),
            QStringLiteral("Version"), QStringLiteral("WorkloadGroup")};
        qr.rows.append(QVector<QVariant>{
            QStringLiteral("42"), QStringLiteral("kill_slow"),
            QStringLiteral("query_time > 30000"), QStringLiteral("cancel_query"),
            10, QStringLiteral("false"), QStringLiteral("1"), QStringLiteral("bi_group")});

        const auto parsed = parseDorisWorkloadPolicies(qr);
        QCOMPARE(int(parsed.size()), 1);
        QCOMPARE(parsed.at(0).id, QStringLiteral("42"));
        QCOMPARE(parsed.at(0).name, QStringLiteral("kill_slow"));
        QCOMPARE(parsed.at(0).conditions, QStringLiteral("query_time > 30000"));
        QCOMPARE(parsed.at(0).actions, QStringLiteral("cancel_query"));
        QCOMPARE(parsed.at(0).priority, 10);
        QVERIFY(!parsed.at(0).enabled);
        QCOMPARE(parsed.at(0).version, QStringLiteral("1"));
        QCOMPARE(parsed.at(0).workloadGroup, QStringLiteral("bi_group"));
    }

    void rowPolicySqlAndParser() {
        QCOMPARE(buildDorisShowRowPoliciesSql(), QStringLiteral("SHOW ROW POLICY;"));
        QCOMPARE(buildDorisShowRowPoliciesSql(QStringLiteral("alice")),
                 QStringLiteral("SHOW ROW POLICY FOR 'alice';"));
        QCOMPARE(buildDorisShowRowPoliciesSql(QStringLiteral("alice@%")),
                 QStringLiteral("SHOW ROW POLICY FOR 'alice'@'%';"));
        QCOMPARE(buildDorisShowRowPoliciesSql(QStringLiteral("ROLE analyst")),
                 QStringLiteral("SHOW ROW POLICY FOR ROLE `analyst`;"));

        DorisRowPolicySpec spec;
        spec.policyName = QStringLiteral("tenant_filter");
        spec.dbName = QStringLiteral("ods");
        spec.tableName = QStringLiteral("orders");
        spec.forRole = false;
        spec.principal = QStringLiteral("alice'1@10.0.%");
        spec.filterType = QStringLiteral("restrictive");
        spec.filterExpr = QStringLiteral("tenant_id = 1001");

        QCOMPARE(buildDorisCreateRowPolicySql(spec),
                 QStringLiteral("CREATE ROW POLICY `tenant_filter` ON `ods`.`orders` "
                                "AS RESTRICTIVE TO 'alice''1'@'10.0.%' USING (tenant_id = 1001);"));

        spec.forRole = true;
        spec.principal = QStringLiteral("analyst");
        spec.filterType = QStringLiteral("PERMISSIVE");
        QCOMPARE(buildDorisCreateRowPolicySql(spec),
                 QStringLiteral("CREATE ROW POLICY `tenant_filter` ON `ods`.`orders` "
                                "AS PERMISSIVE TO ROLE `analyst` USING (tenant_id = 1001);"));

        QCOMPARE(buildDorisDropRowPolicySql(QStringLiteral("tenant_filter"),
                                            QStringLiteral("ods"),
                                            QStringLiteral("orders"),
                                            true,
                                            QStringLiteral("analyst")),
                 QStringLiteral("DROP ROW POLICY `tenant_filter` ON `ods`.`orders` FOR ROLE `analyst`;"));
        QCOMPARE(buildDorisDropRowPolicySql(QStringLiteral("tenant_filter"),
                                            QStringLiteral("ods"),
                                            QStringLiteral("orders"),
                                            false,
                                            QString{}),
                 QStringLiteral("DROP ROW POLICY `tenant_filter` ON `ods`.`orders`;"));

        QueryResult qr;
        qr.columns = QStringList{
            QStringLiteral("PolicyName"), QStringLiteral("DbName"), QStringLiteral("TableName"),
            QStringLiteral("Type"), QStringLiteral("FilterType"), QStringLiteral("WherePredicate"),
            QStringLiteral("OriginStmt"), QStringLiteral("User"), QStringLiteral("RoleName")};
        qr.rows.append(QVector<QVariant>{
            QStringLiteral("tenant_filter"), QStringLiteral("ods"), QStringLiteral("orders"),
            QStringLiteral("ROW"), QStringLiteral("RESTRICTIVE"), QStringLiteral("tenant_id = 1001"),
            QStringLiteral("CREATE ROW POLICY ..."), QStringLiteral("alice"), QString{}});

        const auto parsed = parseDorisRowPolicies(qr);
        QCOMPARE(int(parsed.size()), 1);
        QCOMPARE(parsed.at(0).policyName, QStringLiteral("tenant_filter"));
        QCOMPARE(parsed.at(0).dbName, QStringLiteral("ods"));
        QCOMPARE(parsed.at(0).tableName, QStringLiteral("orders"));
        QCOMPARE(parsed.at(0).filterType, QStringLiteral("RESTRICTIVE"));
        QCOMPARE(parsed.at(0).wherePredicate, QStringLiteral("tenant_id = 1001"));
        QCOMPARE(parsed.at(0).user, QStringLiteral("alice"));
    }

    void auditLogSqlAndParser() {
        DorisAuditLogQuerySpec spec;
        spec.hoursBack = 9999; // clamps to 720
        spec.minQueryTimeMs = -50; // clamps to 0
        spec.userFilter = QStringLiteral("ali'ce\\ops");
        spec.dbFilter = QStringLiteral("ods'db");
        spec.orderBy = QStringLiteral("scan_bytes");
        spec.limit = 9999; // clamps to 500

        const QString sql = buildDorisAuditLogTopSql(spec);
        QVERIFY(sql.contains(QStringLiteral("FROM `__internal_schema`.`audit_log`")));
        QVERIFY(sql.contains(QStringLiteral("INTERVAL 720 HOUR")));
        QVERIFY(sql.contains(QStringLiteral("`query_time` >= 0")));
        QVERIFY(sql.contains(QStringLiteral("`user` = 'ali''ce\\\\ops'")));
        QVERIFY(sql.contains(QStringLiteral("`db` = 'ods''db'")));
        QVERIFY(sql.contains(QStringLiteral("ORDER BY `scan_bytes` DESC")));
        QVERIFY(sql.contains(QStringLiteral("LIMIT 500;")));

        spec.hoursBack = 0; // clamps to 1
        spec.limit = 0; // clamps to 1
        spec.orderBy = QStringLiteral("scan_rows");
        spec.userFilter.clear();
        spec.dbFilter.clear();
        const QString sqlMin = buildDorisAuditLogTopSql(spec);
        QVERIFY(sqlMin.contains(QStringLiteral("INTERVAL 1 HOUR")));
        QVERIFY(sqlMin.contains(QStringLiteral("ORDER BY `scan_rows` DESC")));
        QVERIFY(sqlMin.contains(QStringLiteral("LIMIT 1;")));

        QueryResult qr;
        qr.columns = QStringList{
            QStringLiteral("query_id"), QStringLiteral("time"), QStringLiteral("user"),
            QStringLiteral("db"), QStringLiteral("state"), QStringLiteral("query_time"),
            QStringLiteral("scan_bytes"), QStringLiteral("scan_rows"),
            QStringLiteral("return_rows"), QStringLiteral("stmt")};
        qr.rows.append(QVector<QVariant>{
            QStringLiteral("q-123"), QStringLiteral("2026-12-24 10:00:00"),
            QStringLiteral("alice"), QStringLiteral("ods"), QStringLiteral("EOF"),
            qint64(4520), qint64(1048576), qint64(250000), qint64(100),
            QStringLiteral("SELECT * FROM orders")});

        const auto parsed = parseDorisAuditLogEntries(qr);
        QCOMPARE(int(parsed.size()), 1);
        QCOMPARE(parsed.at(0).queryId, QStringLiteral("q-123"));
        QCOMPARE(parsed.at(0).queryTimeMs, qint64(4520));
        QCOMPARE(parsed.at(0).scanBytes, qint64(1048576));
        QCOMPARE(parsed.at(0).scanRows, qint64(250000));
        QCOMPARE(parsed.at(0).returnRows, qint64(100));
        QCOMPARE(parsed.at(0).stmt, QStringLiteral("SELECT * FROM orders"));
    }

    void validationErrors() {
        DorisWorkloadGroupSpec badGroup;
        badGroup.name = QString{};
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateWorkloadGroupSql(badGroup), std::runtime_error);
        badGroup.name = QStringLiteral("g1");
        badGroup.cpuShare = 0;
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateWorkloadGroupSql(badGroup), std::runtime_error);
        badGroup.cpuShare = 10;
        badGroup.memoryLimit = QStringLiteral("150%");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateWorkloadGroupSql(badGroup), std::runtime_error);
        badGroup.memoryLimit = QStringLiteral("30%");
        badGroup.maxConcurrency = -1;
        QVERIFY_EXCEPTION_THROWN(buildDorisAlterWorkloadGroupSql(badGroup), std::runtime_error);

        DorisWorkloadPolicySpec badPolicy;
        badPolicy.name = QStringLiteral("p1");
        badPolicy.conditions = QString{};
        badPolicy.actions = QStringLiteral("cancel_query");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateWorkloadPolicySql(badPolicy), std::runtime_error);
        badPolicy.conditions = QStringLiteral("query_time > 1; DROP TABLE t");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateWorkloadPolicySql(badPolicy), std::runtime_error);
        badPolicy.conditions = QStringLiteral("query_time > 1");
        badPolicy.priority = 101;
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateWorkloadPolicySql(badPolicy), std::runtime_error);

        DorisRowPolicySpec badRow;
        badRow.policyName = QStringLiteral("rp1");
        badRow.dbName = QStringLiteral("ods");
        badRow.tableName = QStringLiteral("orders");
        badRow.principal = QStringLiteral("alice");
        badRow.filterType = QStringLiteral("INVALID");
        badRow.filterExpr = QStringLiteral("tenant_id = 1");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRowPolicySql(badRow), std::runtime_error);
        badRow.filterType = QStringLiteral("RESTRICTIVE");
        badRow.filterExpr = QStringLiteral("1=1; DROP TABLE orders");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRowPolicySql(badRow), std::runtime_error);
        badRow.filterExpr = QStringLiteral("1=1");
        badRow.principal.clear();
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRowPolicySql(badRow), std::runtime_error);

        DorisAuditLogQuerySpec badAudit;
        badAudit.orderBy = QStringLiteral("stmt; DROP TABLE t");
        QVERIFY_EXCEPTION_THROWN(buildDorisAuditLogTopSql(badAudit), std::runtime_error);
    }

    void governancePagePreviewAndFetchCallbacks() {
        QString lastComment;
        QString lastSql;
        QString lastStatus;
        QString lastTone;
        QString lastFetchSql;
        std::function<void(const QueryResult &)> lastFetchCallback;

        ui::DorisPageHost host;
        host.profile.database = QStringLiteral("ods");
        host.previewSql = [&](const QString &comment, const QString &sql, const QString &status) {
            lastComment = comment;
            lastSql = sql;
            lastStatus = status;
        };
        host.setStatus = [&](const QString &text, const QString &tone) {
            lastStatus = text;
            lastTone = tone;
        };
        host.runFetchSql = [&](const QString &, const QString &, const QString &sql, int,
                               std::function<void(const QueryResult &)> cb) {
            lastFetchSql = sql;
            lastFetchCallback = std::move(cb);
        };

        ui::DorisGovernancePage page(host);

        // Preview workload group SQL
        auto *groupName = page.findChild<QLineEdit *>(QStringLiteral("dorisGovGroupName"));
        QVERIFY(groupName);
        groupName->setText(QStringLiteral("bi_group"));
        page.previewCreateWorkloadGroupSql();
        QVERIFY(lastSql.contains(QStringLiteral("CREATE WORKLOAD GROUP IF NOT EXISTS `bi_group`")));

        // Preview row policy SQL
        auto *rowTable = page.findChild<QLineEdit *>(QStringLiteral("dorisGovRowTable"));
        auto *rowPolicy = page.findChild<QLineEdit *>(QStringLiteral("dorisGovRowPolicyName"));
        auto *rowPrincipal = page.findChild<QLineEdit *>(QStringLiteral("dorisGovRowPrincipal"));
        auto *rowExpr = page.findChild<QLineEdit *>(QStringLiteral("dorisGovRowFilterExpr"));
        auto *rowForRole = page.findChild<QCheckBox *>(QStringLiteral("dorisGovRowForRole"));
        QVERIFY(rowTable && rowPolicy && rowPrincipal && rowExpr && rowForRole);
        rowTable->setText(QStringLiteral("orders"));
        rowPolicy->setText(QStringLiteral("rp_tenant"));
        rowForRole->setChecked(true);
        rowPrincipal->setText(QStringLiteral("analyst"));
        rowExpr->setText(QStringLiteral("tenant_id = 7"));
        page.previewCreateRowPolicySql();
        QVERIFY(lastSql.contains(
            QStringLiteral("CREATE ROW POLICY `rp_tenant` ON `ods`.`orders` "
                           "AS RESTRICTIVE TO ROLE `analyst` USING (tenant_id = 7);")));

        // Preview audit log SQL
        auto *auditUser = page.findChild<QLineEdit *>(QStringLiteral("dorisGovAuditUser"));
        auto *auditOrder = page.findChild<QComboBox *>(QStringLiteral("dorisGovAuditOrderBy"));
        QVERIFY(auditUser && auditOrder);
        auditUser->setText(QStringLiteral("bob"));
        auditOrder->setCurrentIndex(1); // scan_bytes
        page.previewAuditLogSql();
        QVERIFY(lastSql.contains(QStringLiteral("FROM `__internal_schema`.`audit_log`")));
        QVERIFY(lastSql.contains(QStringLiteral("`user` = 'bob'")));
        QVERIFY(lastSql.contains(QStringLiteral("ORDER BY `scan_bytes` DESC")));

        // Invalid input reports error via host.setStatus without crashing
        groupName->clear();
        page.previewCreateWorkloadGroupSql();
        QCOMPARE(lastTone, QStringLiteral("error"));

        // Fetch workload groups populates table and clicking row populates form
        auto *refreshGroupsBtn =
            page.findChild<QPushButton *>(QStringLiteral("dorisGovRefreshGroupsBtn"));
        QVERIFY(refreshGroupsBtn);
        refreshGroupsBtn->click();
        QCOMPARE(lastFetchSql, QStringLiteral("SHOW WORKLOAD GROUPS;"));
        QVERIFY(bool(lastFetchCallback));

        QueryResult gRes;
        gRes.columns = QStringList{QStringLiteral("Id"), QStringLiteral("Name"),
                                   QStringLiteral("cpu_share"), QStringLiteral("memory_limit")};
        gRes.rows.append(QVector<QVariant>{QStringLiteral("1"), QStringLiteral("wg_alpha"),
                                           QStringLiteral("30"), QStringLiteral("40%")});
        lastFetchCallback(gRes);
        auto *groupsTable = page.findChild<QTableWidget *>(QStringLiteral("dorisGovGroupsTable"));
        QVERIFY(groupsTable);
        QCOMPARE(groupsTable->rowCount(), 1);
        groupsTable->setCurrentCell(0, 0);
        QCOMPARE(groupName->text(), QStringLiteral("wg_alpha"));

        // Busy & theme refresh
        page.setBusy(true);
        QVERIFY(!refreshGroupsBtn->isEnabled());
        page.setBusy(false);
        QVERIFY(refreshGroupsBtn->isEnabled());
        page.refreshThemeStyles();
    }
};

QTEST_MAIN(DorisGovernanceTest)
#include "doris_governance_test.moc"
