// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cli_ci_commands.hpp"
#include "cli_governance_commands.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

const QString kRawPhone = QStringLiteral("13812345678");
const QString kRawIdCard = QStringLiteral("11010519491231002X");
const QString kRawAwsKey = QStringLiteral("AKIA1234567890ABCDEF");
const QString kRawJwt = QStringLiteral("eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.abcDEF1234567890");

QString seedGovernanceDb(const QString &dirPath, bool includeSensitive) {
    const QString dbPath = QDir(dirPath).filePath(includeSensitive ? QStringLiteral("dirty.sqlite")
                                                                 : QStringLiteral("clean.sqlite"));
    QFile seed(dbPath);
    if (!seed.open(QIODevice::WriteOnly))
        return {};
    seed.close();

    ConnectionProfile p;
    p.driver = DatabaseKind::SQLite;
    p.database = dbPath;
    p.credentialSource = CredentialSource::Passwordless;
    auto db = connectDatabase(p);
    const Cancellation cancel = cancellation();

    db->execute(QStringLiteral("PRAGMA foreign_keys = ON"), {}, cancel);
    db->execute(QStringLiteral(
                    "CREATE TABLE users ("
                    "  id INTEGER PRIMARY KEY,"
                    "  name TEXT,"
                    "  phone TEXT,"
                    "  id_card TEXT,"
                    "  email TEXT,"
                    "  api_token TEXT,"
                    "  bio VARCHAR(512)"
                    ")"),
                {}, cancel);
    db->execute(QStringLiteral(
                    "CREATE TABLE orders ("
                    "  id INTEGER PRIMARY KEY,"
                    "  user_id INTEGER NOT NULL,"
                    "  total_cents INTEGER,"
                    "  FOREIGN KEY (user_id) REFERENCES users(id)"
                    ")"),
                {}, cancel);
    db->execute(QStringLiteral(
                    "CREATE TABLE order_items ("
                    "  id INTEGER PRIMARY KEY,"
                    "  order_id INTEGER NOT NULL,"
                    "  sku TEXT,"
                    "  FOREIGN KEY (order_id) REFERENCES orders(id)"
                    ")"),
                {}, cancel);
    db->execute(QStringLiteral("CREATE INDEX idx_orders_user ON orders(user_id)"), {}, cancel);
    db->execute(QStringLiteral("CREATE INDEX idx_orders_user_dup ON orders(user_id)"), {}, cancel);

    if (includeSensitive) {
        db->executeBound(
            QStringLiteral("INSERT INTO users (id, name, phone, id_card, email, api_token, bio) "
                           "VALUES (1, 'Alice', ?, ?, 'alice@acme.corp', ?, 'hi'),"
                           "       (2, 'Bob',   ?, ?, 'bob@acme.corp',   ?, 'ok')"),
            {kRawPhone, kRawIdCard, kRawAwsKey, QStringLiteral("13987654321"), kRawIdCard, kRawJwt},
            {}, cancel);
    } else {
        db->execute(
            QStringLiteral("INSERT INTO users (id, name, phone, id_card, email, api_token, bio) "
                           "VALUES (1, 'Sample', 'N/A', 'N/A', 'user@example.com', 'none', 'short')"),
            {}, cancel);
    }
    db->execute(QStringLiteral("INSERT INTO orders (id, user_id, total_cents) VALUES (10, 1, 9900), (11, 2, 4200)"),
                {}, cancel);
    db->execute(QStringLiteral("INSERT INTO order_items (id, order_id, sku) VALUES (100, 10, 'SKU-A'), (101, 11, 'SKU-B')"),
                {}, cancel);
    return dbPath;
}

bool containsAnyRawSecret(const QByteArray &bytes) {
    return bytes.contains(kRawPhone.toUtf8()) ||
           bytes.contains(kRawIdCard.toUtf8()) ||
           bytes.contains(kRawAwsKey.toUtf8()) ||
           bytes.contains(kRawJwt.toUtf8());
}

} // namespace

class GovernanceCliMcpTest final : public QObject {
    Q_OBJECT

private slots:
    void cliPiiScanRedactsAndGates() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dirtyDb = seedGovernanceDb(dir.path(), true);
        const QString cleanDb = seedGovernanceDb(dir.path(), false);
        QVERIFY(!dirtyDb.isEmpty() && !cleanDb.isEmpty());
        const QString sqlOutPath = dir.filePath(QStringLiteral("mask.sql"));

        QVERIFY(cli::isCiCommand(QStringLiteral("pii-scan")));
        QVERIFY(cli::isCiCommand(QStringLiteral("storage-audit")));
        QVERIFY(cli::isCiCommand(QStringLiteral("subset-extract")));

        QByteArray out, err;
        int rc = cli::runCiCommand(
            QStringLiteral("pii-scan"),
            {QStringLiteral("quesail-cli"), QStringLiteral("pii-scan"),
             QStringLiteral("--sqlite"), dirtyDb,
             QStringLiteral("--format"), QStringLiteral("json"),
             QStringLiteral("--sql-out"), sqlOutPath,
             QStringLiteral("--fail-on"), QStringLiteral("high")},
            &out, &err);
        QCOMPARE(rc, 2);
        QVERIFY2(!containsAnyRawSecret(out), "Raw sensitive value leaked in JSON output");
        const QJsonObject obj = QJsonDocument::fromJson(out).object();
        QVERIFY(obj.value(QStringLiteral("findings")).toArray().size() >= 3);
        QVERIFY(QFileInfo::exists(sqlOutPath));

        out.clear();
        err.clear();
        rc = cli::runCiCommand(
            QStringLiteral("pii-scan"),
            {QStringLiteral("quesail-cli"), QStringLiteral("pii-scan"),
             QStringLiteral("--sqlite"), dirtyDb,
             QStringLiteral("--format"), QStringLiteral("markdown")},
            &out, &err);
        QCOMPARE(rc, 0);
        QVERIFY(!containsAnyRawSecret(out));
        QVERIFY(QString::fromUtf8(out).contains(QStringLiteral("users")));

        out.clear();
        err.clear();
        rc = cli::runCiCommand(
            QStringLiteral("pii-scan"),
            {QStringLiteral("quesail-cli"), QStringLiteral("pii-scan"),
             QStringLiteral("--sqlite"), cleanDb,
             QStringLiteral("--format"), QStringLiteral("json"),
             QStringLiteral("--fail-on"), QStringLiteral("high")},
            &out, &err);
        QCOMPARE(rc, 0);
    }

    void cliStorageAuditFormatsAndGates() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = seedGovernanceDb(dir.path(), true);
        const QString reportPath = dir.filePath(QStringLiteral("storage.md"));

        QByteArray out, err;
        int rc = cli::runCiCommand(
            QStringLiteral("storage-audit"),
            {QStringLiteral("quesail-cli"), QStringLiteral("storage-audit"),
             QStringLiteral("--sqlite"), dbPath,
             QStringLiteral("--format"), QStringLiteral("json")},
            &out, &err);
        QCOMPARE(rc, 0);
        const QJsonObject obj = QJsonDocument::fromJson(out).object();
        QVERIFY(obj.value(QStringLiteral("ok")).toBool());
        QVERIFY(obj.contains(QStringLiteral("counts")));

        out.clear();
        err.clear();
        rc = cli::runCiCommand(
            QStringLiteral("storage-audit"),
            {QStringLiteral("quesail-cli"), QStringLiteral("storage-audit"),
             QStringLiteral("--sqlite"), dbPath,
             QStringLiteral("--format"), QStringLiteral("markdown"),
             QStringLiteral("--out"), reportPath},
            &out, &err);
        QCOMPARE(rc, 0);
        QVERIFY(QFileInfo::exists(reportPath));
    }

    void cliSubsetExtractPlanAndSqliteTarget() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString srcDb = seedGovernanceDb(dir.path(), true);
        const QString targetDb = dir.filePath(QStringLiteral("subset_out.sqlite"));
        const QString exportSql = dir.filePath(QStringLiteral("subset_out.sql"));

        QByteArray out, err;
        int rc = cli::runCiCommand(
            QStringLiteral("subset-extract"),
            {QStringLiteral("quesail-cli"), QStringLiteral("subset-extract"),
             QStringLiteral("--sqlite"), srcDb,
             QStringLiteral("--seed-table"), QStringLiteral("orders"),
             QStringLiteral("--plan-only"),
             QStringLiteral("--format"), QStringLiteral("json")},
            &out, &err);
        QCOMPARE(rc, 0);
        const QJsonObject planObj = QJsonDocument::fromJson(out).object();
        QVERIFY(planObj.value(QStringLiteral("ok")).toBool());
        QCOMPARE(planObj.value(QStringLiteral("mode")).toString(), QStringLiteral("plan"));
        QCOMPARE(planObj.value(QStringLiteral("orderedTables")).toArray().size(), 3);

        out.clear();
        err.clear();
        rc = cli::runCiCommand(
            QStringLiteral("subset-extract"),
            {QStringLiteral("quesail-cli"), QStringLiteral("subset-extract"),
             QStringLiteral("--sqlite"), srcDb,
             QStringLiteral("--seed-table"), QStringLiteral("orders"),
             QStringLiteral("--seed-where"), QStringLiteral("id = 10"),
             QStringLiteral("--salt"), QStringLiteral("ci-test-salt"),
             QStringLiteral("--target-sqlite"), targetDb,
             QStringLiteral("--export-sql"), exportSql,
             QStringLiteral("--format"), QStringLiteral("json")},
            &out, &err);
        QVERIFY2(rc == 0, qPrintable(QString::fromUtf8(err)));
        const QJsonObject repObj = QJsonDocument::fromJson(out).object();
        QVERIFY(repObj.value(QStringLiteral("fkCheckPassed")).toBool());
        QVERIFY(repObj.value(QStringLiteral("totalRowsExtracted")).toInt() >= 3);
        QVERIFY(QFileInfo::exists(targetDb));
        QVERIFY(QFileInfo::exists(exportSql));

        // Verify target SQLite has masked PII and intact FK rows.
        ConnectionProfile dst;
        dst.driver = DatabaseKind::SQLite;
        dst.database = targetDb;
        dst.credentialSource = CredentialSource::Passwordless;
        auto db = connectDatabase(dst);
        const auto userRows = db->execute(QStringLiteral("SELECT phone FROM users WHERE id = 1"), {}, cancellation());
        QVERIFY(userRows.error.isEmpty());
        QCOMPARE(userRows.rows.size(), 1);
        QVERIFY(userRows.rows.first().first().toString() != kRawPhone);
    }

    void mcpGovernanceToolsPermissionsAndSafety() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString wsDir = QDir(dir.path()).filePath(QStringLiteral("ws"));
        QDir().mkpath(wsDir);
        const QString workspace = localStorePath(wsDir);
        const QString srcDb = seedGovernanceDb(dir.path(), true);

        ConnectionProfile p;
        p.id = QStringLiteral("gov-sqlite");
        p.name = QStringLiteral("Gov SQLite");
        p.driver = DatabaseKind::SQLite;
        p.database = srcDb;
        p.credentialSource = CredentialSource::Passwordless;
        ProfileStore(workspace).save({p});

        // Verify tool registration and readOnly/write classification.
        const QJsonArray allTools = agentToolDefinitions();
        QStringList toolNames;
        for (int i = 0; i < int(allTools.size()); ++i)
            toolNames.append(allTools.at(i).toObject().value(QStringLiteral("name")).toString());
        QVERIFY(toolNames.contains(QStringLiteral("quesail_pii_scan")));
        QVERIFY(toolNames.contains(QStringLiteral("quesail_storage_audit")));
        QVERIFY(toolNames.contains(QStringLiteral("quesail_subset_plan")));
        QVERIFY(toolNames.contains(QStringLiteral("quesail_subset_extract")));

        QVERIFY(!isAgentWriteTool(QStringLiteral("quesail_pii_scan")));
        QVERIFY(!isAgentWriteTool(QStringLiteral("quesail_storage_audit")));
        QVERIFY(!isAgentWriteTool(QStringLiteral("quesail_subset_plan")));
        QVERIFY(isAgentWriteTool(QStringLiteral("quesail_subset_extract")));

        // Scoped definitions must exclude write tool quesail_subset_extract.
        const QJsonArray scoped = scopedAgentToolDefinitions({p.id, p.database, QStringLiteral("main")});
        QStringList scopedNames;
        for (int i = 0; i < int(scoped.size()); ++i)
            scopedNames.append(scoped.at(i).toObject().value(QStringLiteral("name")).toString());
        QVERIFY(scopedNames.contains(QStringLiteral("quesail_pii_scan")));
        QVERIFY(scopedNames.contains(QStringLiteral("quesail_storage_audit")));
        QVERIFY(scopedNames.contains(QStringLiteral("quesail_subset_plan")));
        QVERIFY(!scopedNames.contains(QStringLiteral("quesail_subset_extract")));

        // Denied before grant.
        QCOMPARE(runAgentTool(workspace, QStringLiteral("quesail_pii_scan"), {{QStringLiteral("connection"), p.id}}).code,
                 QStringLiteral("ACCESS_DENIED"));

        // Grant ReadOnly and run all 4 tools.
        QJsonObject policy;
        setAgentPermission(policy, p, AgentPermission::ReadOnly);
        saveAgentPolicy(workspace, policy);

        const AgentToolResult piiRes = runAgentTool(
            workspace, QStringLiteral("quesail_pii_scan"),
            {{QStringLiteral("connection"), p.id}, {QStringLiteral("sampleRowsPerTable"), 50}});
        QVERIFY2(piiRes, qPrintable(piiRes.code + QStringLiteral(" ") + piiRes.message));
        QVERIFY(!containsAnyRawSecret(QJsonDocument(piiRes.data).toJson()));
        QVERIFY(piiRes.data.value(QStringLiteral("findings")).toArray().size() >= 3);

        const AgentToolResult storageRes = runAgentTool(
            workspace, QStringLiteral("quesail_storage_audit"),
            {{QStringLiteral("connection"), p.id}});
        QVERIFY2(storageRes, qPrintable(storageRes.code + QStringLiteral(" ") + storageRes.message));
        QVERIFY(storageRes.data.contains(QStringLiteral("counts")));

        const AgentToolResult planRes = runScopedAgentTool(
            workspace, {p.id, p.database, QStringLiteral("main")},
            QStringLiteral("quesail_subset_plan"),
            {{QStringLiteral("seedTable"), QStringLiteral("orders")}});
        QVERIFY2(planRes, qPrintable(planRes.code + QStringLiteral(" ") + planRes.message));
        QCOMPARE(planRes.data.value(QStringLiteral("orderedTables")).toArray().size(), 3);

        // Protected workspace DB target must be rejected.
        const AgentToolResult badTarget = runAgentTool(
            workspace, QStringLiteral("quesail_subset_extract"),
            {{QStringLiteral("connection"), p.id},
             {QStringLiteral("seedTable"), QStringLiteral("orders")},
             {QStringLiteral("targetSqlitePath"), workspace}});
        QCOMPARE(badTarget.code, QStringLiteral("PROTECTED_TARGET"));

        // Extract to a safe temp SQLite target.
        const QString mcpOutDb = dir.filePath(QStringLiteral("mcp_subset.sqlite"));
        const AgentToolResult extractRes = runAgentTool(
            workspace, QStringLiteral("quesail_subset_extract"),
            {{QStringLiteral("connection"), p.id},
             {QStringLiteral("seedTable"), QStringLiteral("orders")},
             {QStringLiteral("seedWhere"), QStringLiteral("id = 10")},
             {QStringLiteral("deterministicSalt"), QStringLiteral("mcp-salt")},
             {QStringLiteral("targetSqlitePath"), mcpOutDb}});
        QVERIFY2(extractRes, qPrintable(extractRes.code + QStringLiteral(" ") + extractRes.message));
        QVERIFY(extractRes.data.value(QStringLiteral("fkCheckPassed")).toBool());
        QVERIFY(QFileInfo::exists(mcpOutDb));
    }
};

QTEST_MAIN(GovernanceCliMcpTest)
#include "governance_cli_mcp_test.moc"
