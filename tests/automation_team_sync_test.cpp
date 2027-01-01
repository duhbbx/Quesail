#include "quesail/automation_pipeline.hpp"
#include "quesail/compare_runtime.hpp"
#include "quesail/database.hpp"
#include "quesail/team_sync.hpp"

#include <QByteArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>
#include <atomic>
#include <stdexcept>

namespace {

quesail::ConnectionProfile sqliteFixture(const QString &id, const QString &name, const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error(file.errorString().toStdString());

    quesail::ConnectionProfile p;
    p.id = id;
    p.name = name;
    p.driver = quesail::DatabaseKind::SQLite;
    p.database = path;
    return p;
}

const quesail::TeamConnectionSpec *findConn(const quesail::TeamWorkspaceBundle &bundle, const QString &id) {
    for (const auto &c : bundle.connections) {
        if (c.id == id)
            return &c;
    }
    return nullptr;
}

const quesail::TeamSnippetSpec *findSnip(const quesail::TeamWorkspaceBundle &bundle, const QString &id) {
    for (const auto &s : bundle.snippets) {
        if (s.id == id)
            return &s;
    }
    return nullptr;
}

} // namespace

class AutomationTeamSyncTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { quesail::installCompareRuntimeHooks(); }
    void serializeAndFileRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        quesail::AutomationPipeline p;
        p.id = QStringLiteral("pipe-1");
        p.name = QStringLiteral("Nightly Verification");
        p.stopOnError = true;

        quesail::AutomationStep s1;
        s1.id = QStringLiteral("s1");
        s1.name = QStringLiteral("Seed Table");
        s1.kind = quesail::AutomationStepKind::RunSqlScript;
        s1.connectionId = QStringLiteral("conn-src");
        s1.sourceSchema = QStringLiteral("main");
        s1.sqlOrPath = QStringLiteral("SELECT 1;");
        s1.maxRetries = 2;
        s1.enabled = true;

        quesail::AutomationStep s2;
        s2.id = QStringLiteral("s2");
        s2.name = QStringLiteral("Transfer Data");
        s2.kind = quesail::AutomationStepKind::DataTransfer;
        s2.connectionId = QStringLiteral("conn-src");
        s2.targetConnectionId = QStringLiteral("conn-dst");
        s2.sourceSchema = QStringLiteral("main");
        s2.targetSchema = QStringLiteral("main");
        s2.tableName = QStringLiteral("users");

        quesail::AutomationStep s3;
        s3.id = QStringLiteral("s3");
        s3.name = QStringLiteral("Check Schema");
        s3.kind = quesail::AutomationStepKind::SchemaCompareCheck;
        s3.connectionId = QStringLiteral("conn-src");
        s3.targetConnectionId = QStringLiteral("conn-dst");
        s3.failOnDrift = true;

        quesail::AutomationStep s4;
        s4.id = QStringLiteral("s4");
        s4.name = QStringLiteral("Check Data");
        s4.kind = quesail::AutomationStepKind::DataCompareCheck;
        s4.connectionId = QStringLiteral("conn-src");
        s4.targetConnectionId = QStringLiteral("conn-dst");
        s4.tableName = QStringLiteral("users");
        s4.failOnDrift = true;

        quesail::AutomationStep s5;
        s5.id = QStringLiteral("s5");
        s5.name = QStringLiteral("Export CSV");
        s5.kind = quesail::AutomationStepKind::ExportQueryResult;
        s5.connectionId = QStringLiteral("conn-dst");
        s5.sqlOrPath = QStringLiteral("SELECT * FROM users");
        s5.exportPath = dir.filePath(QStringLiteral("users.csv"));
        s5.exportFormat = quesail::ResultExportFormat::Csv;
        s5.enabled = false;

        p.steps = {s1, s2, s3, s4, s5};

        const QJsonObject obj = quesail::serializeAutomationPipeline(p);
        QVERIFY(!QJsonDocument(obj).toJson().contains("password"));
        const quesail::AutomationPipeline parsed = quesail::parseAutomationPipeline(obj);
        QCOMPARE(parsed, p);

        const QString filePath = dir.filePath(QStringLiteral("pipeline.json"));
        QString err;
        QVERIFY2(quesail::saveAutomationPipelineFile(filePath, p, &err), qPrintable(err));

        quesail::AutomationPipeline loaded;
        QVERIFY2(quesail::loadAutomationPipelineFile(filePath, loaded, &err), qPrintable(err));
        QCOMPARE(loaded, p);
    }

    void endToEndSqliteAutomationPipeline() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto src = sqliteFixture(QStringLiteral("src"), QStringLiteral("SourceDB"),
                                       dir.filePath(QStringLiteral("src.sqlite")));
        const auto dst = sqliteFixture(QStringLiteral("dst"), QStringLiteral("TargetDB"),
                                       dir.filePath(QStringLiteral("dst.sqlite")));
        const QString csvOut = dir.filePath(QStringLiteral("exported.csv"));

        quesail::AutomationPipeline p;
        p.id = QStringLiteral("e2e");
        p.name = QStringLiteral("E2E SQLite Pipeline");
        p.stopOnError = true;

        quesail::AutomationStep stepSql;
        stepSql.id = QStringLiteral("1");
        stepSql.name = QStringLiteral("Create & Seed");
        stepSql.kind = quesail::AutomationStepKind::RunSqlScript;
        stepSql.connectionId = QStringLiteral("src");
        stepSql.sqlOrPath = QStringLiteral(
            "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL);"
            "INSERT INTO users (id, name) VALUES (1, 'Alice'), (2, 'Bob');");

        quesail::AutomationStep stepTransfer;
        stepTransfer.id = QStringLiteral("2");
        stepTransfer.name = QStringLiteral("Sync Users Table");
        stepTransfer.kind = quesail::AutomationStepKind::DataTransfer;
        stepTransfer.connectionId = QStringLiteral("src");
        stepTransfer.targetConnectionId = QStringLiteral("dst");
        stepTransfer.sourceSchema = QStringLiteral("main");
        stepTransfer.targetSchema = QStringLiteral("main");
        stepTransfer.tableName = QStringLiteral("users");

        quesail::AutomationStep stepSchema;
        stepSchema.id = QStringLiteral("3");
        stepSchema.name = QStringLiteral("Verify Schema");
        stepSchema.kind = quesail::AutomationStepKind::SchemaCompareCheck;
        stepSchema.connectionId = QStringLiteral("src");
        stepSchema.targetConnectionId = QStringLiteral("dst");
        stepSchema.sourceSchema = QStringLiteral("main");
        stepSchema.targetSchema = QStringLiteral("main");
        stepSchema.failOnDrift = true;

        quesail::AutomationStep stepData;
        stepData.id = QStringLiteral("4");
        stepData.name = QStringLiteral("Verify Data");
        stepData.kind = quesail::AutomationStepKind::DataCompareCheck;
        stepData.connectionId = QStringLiteral("src");
        stepData.targetConnectionId = QStringLiteral("dst");
        stepData.sourceSchema = QStringLiteral("main");
        stepData.targetSchema = QStringLiteral("main");
        stepData.tableName = QStringLiteral("users");
        stepData.failOnDrift = true;

        quesail::AutomationStep stepExport;
        stepExport.id = QStringLiteral("5");
        stepExport.name = QStringLiteral("Export Users");
        stepExport.kind = quesail::AutomationStepKind::ExportQueryResult;
        stepExport.connectionId = QStringLiteral("dst");
        stepExport.sqlOrPath = QStringLiteral("SELECT id, name FROM users ORDER BY id");
        stepExport.exportPath = csvOut;
        stepExport.exportFormat = quesail::ResultExportFormat::Csv;
        stepExport.tableName = QStringLiteral("users");

        quesail::AutomationStep stepDisabled;
        stepDisabled.id = QStringLiteral("6");
        stepDisabled.name = QStringLiteral("Disabled Step");
        stepDisabled.kind = quesail::AutomationStepKind::RunSqlScript;
        stepDisabled.connectionId = QStringLiteral("src");
        stepDisabled.sqlOrPath = QStringLiteral("DROP TABLE users;");
        stepDisabled.enabled = false;

        p.steps = {stepSql, stepTransfer, stepSchema, stepData, stepExport, stepDisabled};

        const quesail::ProfileResolver resolver = [&](const QString &id, quesail::ConnectionProfile &out) {
            if (id == QLatin1String("src")) {
                out = src;
                return true;
            }
            if (id == QLatin1String("dst")) {
                out = dst;
                return true;
            }
            return false;
        };

        int progressCalls = 0;
        const auto report = quesail::runAutomationPipeline(
            p, resolver, quesail::cancellation(),
            [&](int, int, const QString &) { ++progressCalls; });

        QVERIFY2(report.success, qPrintable(report.error));
        QVERIFY(!report.cancelled);
        QCOMPARE(report.stepReports.size(), 6);
        QVERIFY(progressCalls >= 6);

        for (int i = 0; i < 5; ++i) {
            QVERIFY2(report.stepReports[i].success, qPrintable(report.stepReports[i].error));
            QVERIFY(!report.stepReports[i].skipped);
            QCOMPARE(report.stepReports[i].attempts, 1);
        }
        QVERIFY(report.stepReports[5].skipped);
        QVERIFY(report.stepReports[5].success);

        QFile exportedFile(csvOut);
        QVERIFY(exportedFile.open(QIODevice::ReadOnly));
        const QString csvContent = QString::fromUtf8(exportedFile.readAll());
        QVERIFY(csvContent.contains(QStringLiteral("Alice")));
        QVERIFY(csvContent.contains(QStringLiteral("Bob")));

        const QString md = quesail::formatAutomationReportMarkdown(report);
        QVERIFY(md.contains(QStringLiteral("E2E SQLite Pipeline")));
        QVERIFY(md.contains(QStringLiteral("Verify Schema")));
        QVERIFY(md.contains(QStringLiteral("Export Users")));
    }

    void pipelineDriftStopOnErrorRetryAndCancellation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto src = sqliteFixture(QStringLiteral("src"), QStringLiteral("Src"),
                                       dir.filePath(QStringLiteral("drift_src.sqlite")));
        const auto dst = sqliteFixture(QStringLiteral("dst"), QStringLiteral("Dst"),
                                       dir.filePath(QStringLiteral("drift_dst.sqlite")));

        {
            auto sdb = quesail::connectDatabase(src);
            QVERIFY(sdb->executeDefinition(QStringLiteral("CREATE TABLE t1 (id INTEGER PRIMARY KEY, val TEXT)"),
                                           {}, quesail::cancellation())
                        .error.isEmpty());
            auto ddb = quesail::connectDatabase(dst);
            QVERIFY(ddb->executeDefinition(QStringLiteral("CREATE TABLE t2 (id INTEGER PRIMARY KEY)"),
                                           {}, quesail::cancellation())
                        .error.isEmpty());
        }

        const quesail::ProfileResolver resolver = [&](const QString &id, quesail::ConnectionProfile &out) {
            if (id == QLatin1String("src")) {
                out = src;
                return true;
            }
            if (id == QLatin1String("dst")) {
                out = dst;
                return true;
            }
            return false;
        };

        // 1. Drift failure + stopOnError halts step 2.
        quesail::AutomationPipeline driftPipe;
        driftPipe.name = QStringLiteral("Drift Stop");
        driftPipe.stopOnError = true;

        quesail::AutomationStep cmpStep;
        cmpStep.id = QStringLiteral("cmp");
        cmpStep.name = QStringLiteral("Schema Check");
        cmpStep.kind = quesail::AutomationStepKind::SchemaCompareCheck;
        cmpStep.connectionId = QStringLiteral("src");
        cmpStep.targetConnectionId = QStringLiteral("dst");
        cmpStep.failOnDrift = true;

        quesail::AutomationStep sentinelStep;
        sentinelStep.id = QStringLiteral("sentinel");
        sentinelStep.name = QStringLiteral("Create Sentinel");
        sentinelStep.kind = quesail::AutomationStepKind::RunSqlScript;
        sentinelStep.connectionId = QStringLiteral("dst");
        sentinelStep.sqlOrPath = QStringLiteral("CREATE TABLE should_not_exist (id INT);");

        driftPipe.steps = {cmpStep, sentinelStep};
        const auto driftReport = quesail::runAutomationPipeline(driftPipe, resolver);
        QVERIFY(!driftReport.success);
        QCOMPARE(driftReport.stepReports.size(), 1);
        QVERIFY(!driftReport.stepReports[0].success);

        {
            auto ddb = quesail::connectDatabase(dst);
            const auto checkRes = ddb->execute(
                QStringLiteral("SELECT name FROM sqlite_master WHERE type='table' AND name='should_not_exist'"),
                {}, quesail::cancellation());
            QVERIFY(checkRes.rows.isEmpty());
        }

        // 2. Retry on transient error.
        int resolveCalls = 0;
        const quesail::ProfileResolver flakyResolver = [&](const QString &id, quesail::ConnectionProfile &out) {
            ++resolveCalls;
            if (resolveCalls == 1)
                return false;
            return resolver(id, out);
        };

        quesail::AutomationPipeline retryPipe;
        retryPipe.name = QStringLiteral("Retry Pipe");
        quesail::AutomationStep retryStep;
        retryStep.id = QStringLiteral("r1");
        retryStep.name = QStringLiteral("Flaky SQL");
        retryStep.kind = quesail::AutomationStepKind::RunSqlScript;
        retryStep.connectionId = QStringLiteral("src");
        retryStep.sqlOrPath = QStringLiteral("SELECT 1;");
        retryStep.maxRetries = 1;
        retryPipe.steps = {retryStep};

        const auto retryReport = quesail::runAutomationPipeline(retryPipe, flakyResolver);
        QVERIFY2(retryReport.success, qPrintable(retryReport.error));
        QCOMPARE(retryReport.stepReports.size(), 1);
        QCOMPARE(retryReport.stepReports[0].attempts, 2);

        // 3. Cancellation stops execution immediately.
        auto cancel = quesail::cancellation();
        cancel->store(true);
        const auto cancelReport = quesail::runAutomationPipeline(retryPipe, resolver, cancel);
        QVERIFY(!cancelReport.success);
        QVERIFY(cancelReport.cancelled);
        QCOMPARE(cancelReport.stepReports.size(), 0);
    }

    void teamSyncStripsSecretsAndRejectsInjectedSecrets() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("pg-prod");
        profile.name = QStringLiteral("Orders DB");
        profile.groupId = QStringLiteral("core");
        profile.driver = quesail::DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("db.internal");
        profile.port = 5432;
        profile.database = QStringLiteral("orders");
        profile.user = QStringLiteral("readonly_user");
        profile.environment = quesail::ConnectionEnvironment::Production;
        profile.readOnly = true;

        // Ephemeral in-memory dummy test fixture fields that MUST be stripped.
        profile.password = QStringLiteral("fixture-db-secret-value");
        profile.savePassword = true;
        profile.ssh.enabled = true;
        profile.ssh.host = QStringLiteral("bastion.internal");
        profile.ssh.port = 2222;
        profile.ssh.user = QStringLiteral("jump");
        profile.ssh.password = QStringLiteral("fixture-ssh-secret");
        profile.ssh.passphrase = QStringLiteral("fixture-ssh-passphrase");
        profile.ssh.keyFile = QStringLiteral("/tmp/fixture_id_ed25519");
        profile.http.password = QStringLiteral("fixture-http-secret");
        profile.http.proxyPassword = QStringLiteral("fixture-proxy-secret");
        profile.redis.sentinelPassword = QStringLiteral("fixture-redis-secret");
        profile.ssl.damengKeystorePassword = QStringLiteral("fixture-keystore-secret");

        const quesail::TeamConnectionSpec spec = quesail::toTeamConnectionSpec(profile);
        QCOMPARE(spec.id, QStringLiteral("pg-prod"));
        QCOMPARE(spec.name, QStringLiteral("Orders DB"));
        QCOMPARE(spec.group, QStringLiteral("core"));
        QCOMPARE(spec.driver, quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(spec.host, QStringLiteral("db.internal"));
        QCOMPARE(spec.port, 5432);
        QCOMPARE(spec.database, QStringLiteral("orders"));
        QCOMPARE(spec.username, QStringLiteral("readonly_user"));
        QCOMPARE(spec.environment, quesail::ConnectionEnvironment::Production);
        QCOMPARE(spec.readOnly, true);
        QCOMPARE(spec.sshHost, QStringLiteral("bastion.internal"));
        QCOMPARE(spec.sshPort, 2222);
        QCOMPARE(spec.sshUser, QStringLiteral("jump"));

        const quesail::ConnectionProfile roundTripped = quesail::toLocalConnectionProfile(spec);
        QVERIFY(roundTripped.password.isEmpty());
        QVERIFY(roundTripped.ssh.password.isEmpty());
        QVERIFY(roundTripped.ssh.passphrase.isEmpty());
        QVERIFY(roundTripped.ssh.keyFile.isEmpty());
        QVERIFY(!roundTripped.savePassword);
        QCOMPARE(roundTripped.credentialSource, quesail::CredentialSource::Prompt);

        quesail::TeamWorkspaceBundle bundle;
        bundle.workspaceName = QStringLiteral("Core Team");
        bundle.exportedAtIso = QStringLiteral("2026-01-01T00:00:00Z");
        bundle.connections.append(spec);
        bundle.maskedColumnPatterns = {QStringLiteral("ssn"), QStringLiteral("phone")};

        const QByteArray exported = quesail::exportTeamBundleJson(bundle);
        QVERIFY(!exported.contains("fixture-db-secret-value"));
        QVERIFY(!exported.contains("fixture-ssh-secret"));
        QVERIFY(!exported.contains("fixture-ssh-passphrase"));
        QVERIFY(!exported.contains("fixture_id_ed25519"));
        QVERIFY(!exported.contains("fixture-http-secret"));
        QVERIFY(!exported.contains("fixture-proxy-secret"));
        QVERIFY(!exported.contains("fixture-redis-secret"));
        QVERIFY(!exported.contains("fixture-keystore-secret"));

        QString violation;
        QVERIFY2(quesail::verifyBundleContainsNoSecrets(exported, &violation), qPrintable(violation));

        const QStringList forbiddenKeys = {
            QStringLiteral("password"),
            QStringLiteral("passphrase"),
            QStringLiteral("privateKey"),
            QStringLiteral("secret"),
            QStringLiteral("accessToken"),
            QStringLiteral("apiKey"),
        };
        for (const QString &badKey : forbiddenKeys) {
            const QByteArray tampered = QStringLiteral(
                R"({"formatVersion":1,"connections":[{"id":"c1","%1":"dummy"}]})")
                                            .arg(badKey)
                                            .toUtf8();
            QString reason;
            QVERIFY(!quesail::verifyBundleContainsNoSecrets(tampered, &reason));
            QVERIFY(!reason.isEmpty());

            QString importErr;
            const auto imported = quesail::importTeamBundleJson(tampered, &importErr);
            QVERIFY(imported.connections.isEmpty());
            QVERIFY(!importErr.isEmpty());
        }

        const QByteArray pemTampered = QByteArrayLiteral(
            R"({"formatVersion":1,"snippets":[{"id":"s1","sql":"-----BEGIN RSA PRIVATE KEY-----\nabc"}]})");
        QVERIFY(!quesail::verifyBundleContainsNoSecrets(pemTampered));
    }

    void teamSyncDeterministicExportAndMergeStrategies() {
        quesail::TeamConnectionSpec c1{
            QStringLiteral("c1"), QStringLiteral("Analytics"), QStringLiteral("data"),
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("pg1.local"), 5432,
            QStringLiteral("dw"), QString(), QStringLiteral("analyst"),
            quesail::ConnectionEnvironment::Testing, true, QString(), 22, QString()};
        quesail::TeamConnectionSpec c2{
            QStringLiteral("c2"), QStringLiteral("Billing"), QStringLiteral("fin"),
            quesail::DatabaseKind::MySQL, QStringLiteral("mysql1.local"), 3306,
            QStringLiteral("billing"), QString(), QStringLiteral("reader"),
            quesail::ConnectionEnvironment::Staging, false, QString(), 22, QString()};

        quesail::TeamSnippetSpec sn1{
            QStringLiteral("sn1"), QStringLiteral("Active Users"), QStringLiteral("postgresql"),
            QStringLiteral("SELECT * FROM users WHERE active = TRUE;"), QStringLiteral("ops")};
        quesail::TeamSnippetSpec sn2{
            QStringLiteral("sn2"), QStringLiteral("Daily Orders"), QStringLiteral("mysql"),
            QStringLiteral("SELECT COUNT(*) FROM orders;"), QStringLiteral("bi")};

        quesail::TeamWorkspaceBundle b1;
        b1.workspaceName = QStringLiteral("TeamA");
        b1.exportedAtIso = QStringLiteral("2026-05-01T10:00:00Z");
        b1.connections = {c2, c1};
        b1.snippets = {sn2, sn1};
        b1.maskedColumnPatterns = {QStringLiteral("phone"), QStringLiteral("email"), QStringLiteral("phone")};

        quesail::TeamWorkspaceBundle b2;
        b2.workspaceName = QStringLiteral("TeamA");
        b2.exportedAtIso = QStringLiteral("2026-05-01T10:00:00Z");
        b2.connections = {c1, c2};
        b2.snippets = {sn1, sn2};
        b2.maskedColumnPatterns = {QStringLiteral("email"), QStringLiteral("phone")};

        const QByteArray json1 = quesail::exportTeamBundleJson(b1);
        const QByteArray json2 = quesail::exportTeamBundleJson(b2);
        QCOMPARE(json1, json2);

        QString err;
        const auto parsed = quesail::importTeamBundleJson(json1, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(parsed.connections.size(), 2);
        QCOMPARE(parsed.snippets.size(), 2);
        QCOMPARE(parsed.maskedColumnPatterns, QStringList({QStringLiteral("email"), QStringLiteral("phone")}));

        // Diff + Merge tests
        quesail::TeamWorkspaceBundle local;
        local.workspaceName = QStringLiteral("LocalWS");
        local.connections = {c1, c2};
        local.snippets = {sn1};
        local.maskedColumnPatterns = {QStringLiteral("ssn")};

        quesail::TeamConnectionSpec c1Remote = c1;
        c1Remote.host = QStringLiteral("pg2.team.internal");
        quesail::TeamConnectionSpec c3Remote{
            QStringLiteral("c3"), QStringLiteral("New Team DB"), QStringLiteral("data"),
            quesail::DatabaseKind::SQLite, QString(), 0,
            QStringLiteral("/shared/db.sqlite"), QString(), QString(),
            quesail::ConnectionEnvironment::Development, false, QString(), 22, QString()};

        quesail::TeamSnippetSpec sn1Remote = sn1;
        sn1Remote.sql = QStringLiteral("SELECT id FROM users;");

        quesail::TeamWorkspaceBundle remote;
        remote.workspaceName = QStringLiteral("RemoteWS");
        remote.connections = {c1Remote, c3Remote};
        remote.snippets = {sn1Remote, sn2};
        remote.maskedColumnPatterns = {QStringLiteral("ssn"), QStringLiteral("token_hash")};

        const auto diffs = quesail::diffTeamBundles(local, remote);
        auto findDiff = [&](const QString &cat, const QString &key) -> const quesail::TeamDiffItem * {
            for (const auto &d : diffs) {
                if (d.category == cat && d.key == key)
                    return &d;
            }
            return nullptr;
        };
        QCOMPARE(findDiff(QStringLiteral("connection"), QStringLiteral("c1"))->kind,
                 quesail::TeamDiffKind::Modified);
        QCOMPARE(findDiff(QStringLiteral("connection"), QStringLiteral("c2"))->kind,
                 quesail::TeamDiffKind::OnlyLocal);
        QCOMPARE(findDiff(QStringLiteral("connection"), QStringLiteral("c3"))->kind,
                 quesail::TeamDiffKind::OnlyRemote);
        QCOMPARE(findDiff(QStringLiteral("snippet"), QStringLiteral("sn1"))->kind,
                 quesail::TeamDiffKind::Modified);
        QCOMPARE(findDiff(QStringLiteral("snippet"), QStringLiteral("sn2"))->kind,
                 quesail::TeamDiffKind::OnlyRemote);
        QCOMPARE(findDiff(QStringLiteral("maskedColumnPattern"), QStringLiteral("ssn"))->kind,
                 quesail::TeamDiffKind::Identical);
        QCOMPARE(findDiff(QStringLiteral("maskedColumnPattern"), QStringLiteral("token_hash"))->kind,
                 quesail::TeamDiffKind::OnlyRemote);

        // Strategy 1: KeepLocal
        const auto mKeepLocal = quesail::mergeTeamBundles(local, remote, quesail::TeamMergeStrategy::KeepLocal);
        QCOMPARE(mKeepLocal.connections.size(), 3);
        QCOMPARE(findConn(mKeepLocal, QStringLiteral("c1"))->host, QStringLiteral("pg1.local"));
        QVERIFY(findConn(mKeepLocal, QStringLiteral("c2")) != nullptr);
        QVERIFY(findConn(mKeepLocal, QStringLiteral("c3")) != nullptr);
        QCOMPARE(findSnip(mKeepLocal, QStringLiteral("sn1"))->sql, sn1.sql);
        QVERIFY(findSnip(mKeepLocal, QStringLiteral("sn2")) != nullptr);

        // Strategy 2: UseRemote
        const auto mUseRemote = quesail::mergeTeamBundles(local, remote, quesail::TeamMergeStrategy::UseRemote);
        QCOMPARE(mUseRemote.connections.size(), 3);
        QCOMPARE(findConn(mUseRemote, QStringLiteral("c1"))->host, QStringLiteral("pg2.team.internal"));
        QCOMPARE(findSnip(mUseRemote, QStringLiteral("sn1"))->sql, sn1Remote.sql);

        // Strategy 3: KeepBoth
        const auto mKeepBoth = quesail::mergeTeamBundles(local, remote, quesail::TeamMergeStrategy::KeepBoth);
        QCOMPARE(mKeepBoth.connections.size(), 4);
        QCOMPARE(findConn(mKeepBoth, QStringLiteral("c1"))->host, QStringLiteral("pg1.local"));
        QVERIFY(findConn(mKeepBoth, QStringLiteral("c1-team")) != nullptr);
        QCOMPARE(findConn(mKeepBoth, QStringLiteral("c1-team"))->host, QStringLiteral("pg2.team.internal"));
        QCOMPARE(mKeepBoth.snippets.size(), 3);
        QCOMPARE(findSnip(mKeepBoth, QStringLiteral("sn1"))->sql, sn1.sql);
        QVERIFY(findSnip(mKeepBoth, QStringLiteral("sn1-team")) != nullptr);
        QCOMPARE(findSnip(mKeepBoth, QStringLiteral("sn1-team"))->sql, sn1Remote.sql);
    }
};

QTEST_GUILESS_MAIN(AutomationTeamSyncTest)
#include "automation_team_sync_test.moc"
