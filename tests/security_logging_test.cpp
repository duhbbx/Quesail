#include "quesail/app_logger.hpp"
#include "quesail/auto_updater.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_isolation.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/query_service.hpp"
#include "quesail/safe_result.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

using namespace quesail;

namespace {

QueryOutcome runQuerySync(QueryService &service, const ConnectionProfile &profile, const QString &sql,
                          QueryExecutionOptions options = {}, int timeoutMs = 15000) {
    QSignalSpy spy(&service, &QueryService::completed);
    const bool started = service.run(profile, sql, QueryLimits{}, options);
    if (!started)
        return {};
    if (!spy.wait(timeoutMs) && spy.isEmpty())
        return {};
    return qvariant_cast<QueryOutcome>(spy.takeFirst().at(0));
}

QueryOutcome testConnectionSync(QueryService &service, const ConnectionProfile &profile, int timeoutMs = 15000) {
    QSignalSpy spy(&service, &QueryService::connectionTestCompleted);
    const QString reqId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!service.testConnection(profile, reqId))
        return {};
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (!spy.isEmpty()) {
            const auto args = spy.takeFirst();
            if (args.at(0).toString() == reqId)
                return qvariant_cast<QueryOutcome>(args.at(1));
        }
        spy.wait(100);
    }
    return {};
}

} // namespace

class SecurityLoggingTest : public QObject {
    Q_OBJECT

private slots:
    void redactsConnectionPasswordsInErrorsAndLogs();
    void enforcesOwnerOnlyPermissionsOnLogAndProfileFiles();
    void leveledLoggingAndRotation();
    void parameterizedQueryPreventsSqlInjection();
    void sqliteConnectionTransactionCommitAndRollback();
    void releaseManifestParsesExpectedArtifacts();
    void liveDatabaseIntegrationFromEnv();
    void terminateAndUnhandledExceptionReportRedactsSecrets();
    void driverIsolationInterfaceRemainsInProcessByDefault();
    void safeResultCatchesExceptionsWithoutThrowing();
};

void SecurityLoggingTest::redactsConnectionPasswordsInErrorsAndLogs() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString logDir = tempDir.filePath(QStringLiteral("logs"));
    const QString secretA = QStringLiteral("S3cr3t!Pass#9988");
    const QString secretB = QStringLiteral("Tok_ABC123456789xyz");

    const auto cleanup = qScopeGuard([] {
        shutdownAppLogger();
        clearRedactedSecrets();
        setLogLevel(LogLevel::Info);
    });

    QVERIFY(configureAppLogger(logDir, 64 * 1024, 3));
    setLogLevel(LogLevel::Info);
    registerRedactedSecret(secretA);

    const QString errUri = QStringLiteral("connection failed for postgres://alice:%1@db.internal:5432/prod").arg(secretA);
    const QString sanitizedUri = redactSecrets(errUri);
    QVERIFY(!sanitizedUri.contains(secretA));
    QVERIFY(sanitizedUri.contains(QStringLiteral("[redacted]")));

    const QString kvAndBearer = QStringLiteral("password=%1 Authorization: Bearer %2").arg(secretA, secretB);
    const QString sanitizedKv = redactSecrets(kvAndBearer);
    QVERIFY(!sanitizedKv.contains(secretA));
    QVERIFY(!sanitizedKv.contains(secretB));

    logMessage(LogLevel::Error, QStringLiteral("conn"), errUri + QStringLiteral(" token=") + secretB);

    QFile logFile(activeLogFilePath());
    QVERIFY(logFile.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString logText = QString::fromUtf8(logFile.readAll());
    QVERIFY(!logText.contains(secretA));
    QVERIFY(!logText.contains(secretB));
    QVERIFY(logText.contains(QStringLiteral("[redacted]")));
}

void SecurityLoggingTest::enforcesOwnerOnlyPermissionsOnLogAndProfileFiles() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString logDir = tempDir.filePath(QStringLiteral("logs"));

    const auto cleanup = qScopeGuard([] {
        shutdownAppLogger();
        clearRedactedSecrets();
    });

    QVERIFY(configureAppLogger(logDir));
    logMessage(LogLevel::Info, QStringLiteral("perm"), QStringLiteral("startup ok"));

    const QString profilePath = tempDir.filePath(QStringLiteral("profiles.json"));
    ConnectionProfile profile;
    profile.id = QStringLiteral("test-perm-id");
    profile.name = QStringLiteral("local-sqlite");
    profile.driver = DatabaseKind::SQLite;
    profile.database = tempDir.filePath(QStringLiteral("sample.sqlite"));
    ProfileStore store(profilePath);
    store.save({profile});

#ifndef Q_OS_WIN
    const QFileDevice::Permissions logPerms = QFileInfo(activeLogFilePath()).permissions();
    const QFileDevice::Permissions profPerms = QFileInfo(profilePath).permissions();
    const QFileDevice::Permissions forbidden = QFileDevice::ReadGroup | QFileDevice::WriteGroup |
                                               QFileDevice::ReadOther | QFileDevice::WriteOther;
    QCOMPARE(logPerms & forbidden, QFileDevice::Permissions{});
    QCOMPARE(profPerms & forbidden, QFileDevice::Permissions{});
#endif
}

void SecurityLoggingTest::leveledLoggingAndRotation() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString logDir = tempDir.filePath(QStringLiteral("rot-logs"));

    const auto cleanup = qScopeGuard([] {
        shutdownAppLogger();
        setLogLevel(LogLevel::Info);
    });

    QVERIFY(configureAppLogger(logDir, 320, 2));
    setLogLevel(LogLevel::Info);
    logMessage(LogLevel::Debug, QStringLiteral("test"), QStringLiteral("suppressed-debug-marker"));

    QFile f1(activeLogFilePath());
    QVERIFY(f1.open(QIODevice::ReadOnly | QIODevice::Text));
    QVERIFY(!f1.readAll().contains("suppressed-debug-marker"));
    f1.close();

    setLogLevel(LogLevel::Debug);
    logMessage(LogLevel::Debug, QStringLiteral("test"), QStringLiteral("visible-debug-marker"));
    QFile f2(activeLogFilePath());
    QVERIFY(f2.open(QIODevice::ReadOnly | QIODevice::Text));
    QVERIFY(f2.readAll().contains("visible-debug-marker"));
    f2.close();

    const QString filler(120, QLatin1Char('x'));
    for (int i = 0; i < 8; ++i)
        logMessage(LogLevel::Info, QStringLiteral("rot"), QStringLiteral("line-%1-%2").arg(i).arg(filler));

    QVERIFY(QFileInfo::exists(activeLogFilePath() + QStringLiteral(".1")));
}

void SecurityLoggingTest::parameterizedQueryPreventsSqlInjection() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    ConnectionProfile profile;
    profile.id = QStringLiteral("sqlite-param-sec");
    profile.name = QStringLiteral("sqlite-param-sec");
    profile.driver = DatabaseKind::SQLite;
    profile.database = tempDir.filePath(QStringLiteral("param.db"));
    {
        QFile touch(profile.database);
        QVERIFY(touch.open(QIODevice::WriteOnly));
        touch.close();
    }

    QueryService service;
    const QString sessionId = QStringLiteral("sec-param-session");
    const auto cleanup = qScopeGuard([&] {
        // Ensure worker session closes cleanly before QTemporaryDir tears down.
        QCoreApplication::processEvents();
    });

    const auto setupOutcome = runQuerySync(
        service, profile,
        QStringLiteral("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL);"
                       "INSERT INTO users (name) VALUES ('alice'), ('bob');"),
        {sessionId});
    QCOMPARE(setupOutcome.executedStatements, 2);
    QVERIFY2(setupOutcome.result.error.isEmpty(), qPrintable(setupOutcome.result.error));

    const QString querySql = QStringLiteral("SELECT id, name FROM users WHERE name = :username;");
    const QueryParameterPlan plan = inspectQueryParameters(
        DatabaseKind::SQLite, querySql, profile.database, {});
    QCOMPARE(plan.parameters.size(), 1);

    const QString injectionPayload = QStringLiteral("' OR '1'='1");
    const QVector<BoundQueryStatement> bindings = bindQueryParameters(plan, {QVariant(injectionPayload)});
    QCOMPARE(bindings.size(), 1);
    QCOMPARE(bindings.at(0).values.size(), 1);
    QCOMPARE(bindings.at(0).values.at(0).toString(), injectionPayload);

    QueryExecutionOptions execOpts;
    execOpts.sessionId = sessionId;
    execOpts.bindings = bindings;
    const auto selectOutcome = runQuerySync(service, profile, querySql, execOpts);
    QVERIFY2(selectOutcome.result.error.isEmpty(), qPrintable(selectOutcome.result.error));
    QCOMPARE(selectOutcome.result.rows.size(), 0);

    // Confirm legitimate binding still returns the exact user row.
    QueryExecutionOptions validOpts;
    validOpts.sessionId = sessionId;
    validOpts.bindings = bindQueryParameters(plan, {QVariant(QStringLiteral("alice"))});
    const auto aliceOutcome = runQuerySync(service, profile, querySql, validOpts);
    QVERIFY2(aliceOutcome.result.error.isEmpty(), qPrintable(aliceOutcome.result.error));
    QCOMPARE(aliceOutcome.result.rows.size(), 1);
    QCOMPARE(aliceOutcome.result.rows.at(0).at(1).toString(), QStringLiteral("alice"));
}

void SecurityLoggingTest::sqliteConnectionTransactionCommitAndRollback() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    ConnectionProfile profile;
    profile.id = QStringLiteral("sqlite-tx-sec");
    profile.name = QStringLiteral("sqlite-tx-sec");
    profile.driver = DatabaseKind::SQLite;
    profile.database = tempDir.filePath(QStringLiteral("tx.db"));
    {
        QFile touch(profile.database);
        QVERIFY(touch.open(QIODevice::WriteOnly));
        touch.close();
    }

    QueryService service;
    const QString sessionId = QStringLiteral("sec-tx-session");

    const auto probe = runQuerySync(service, profile, QStringLiteral("SELECT 1 AS ok;"), {sessionId});
    QVERIFY2(probe.result.error.isEmpty(), qPrintable(probe.result.error));
    QCOMPARE(probe.result.rows.size(), 1);
    QCOMPARE(probe.result.rows.at(0).at(0).toInt(), 1);

    const auto createOut = runQuerySync(
        service, profile, QStringLiteral("CREATE TABLE tx_items (v INTEGER);"), {sessionId});
    QVERIFY2(createOut.result.error.isEmpty(), qPrintable(createOut.result.error));

    // Transaction commit persists.
    const auto commitOut = runQuerySync(
        service, profile,
        QStringLiteral("BEGIN; INSERT INTO tx_items VALUES (42); COMMIT;"),
        {sessionId});
    QCOMPARE(commitOut.executedStatements, 3);
    QVERIFY2(commitOut.result.error.isEmpty(), qPrintable(commitOut.result.error));

    const auto afterCommit = runQuerySync(
        service, profile, QStringLiteral("SELECT COUNT(*) FROM tx_items;"), {sessionId});
    QVERIFY2(afterCommit.result.error.isEmpty(), qPrintable(afterCommit.result.error));
    QCOMPARE(afterCommit.result.rows.at(0).at(0).toInt(), 1);

    // Transaction rollback restores state.
    const auto rollbackOut = runQuerySync(
        service, profile,
        QStringLiteral("BEGIN; INSERT INTO tx_items VALUES (99); ROLLBACK;"),
        {sessionId});
    QCOMPARE(rollbackOut.executedStatements, 3);
    QVERIFY2(rollbackOut.result.error.isEmpty(), qPrintable(rollbackOut.result.error));

    const auto afterRollback = runQuerySync(
        service, profile, QStringLiteral("SELECT COUNT(*) FROM tx_items;"), {sessionId});
    QVERIFY2(afterRollback.result.error.isEmpty(), qPrintable(afterRollback.result.error));
    QCOMPARE(afterRollback.result.rows.at(0).at(0).toInt(), 1);

    // Invalid query produces clear error without crashing.
    const auto invalidOut = runQuerySync(
        service, profile, QStringLiteral("SELECT * FROM missing_sec_table;"), {sessionId});
    QVERIFY(!invalidOut.result.error.trimmed().isEmpty());
}

void SecurityLoggingTest::releaseManifestParsesExpectedArtifacts() {
    const QJsonObject obj{
        {QStringLiteral("version"), QStringLiteral("0.59.95")},
        {QStringLiteral("channel"), QStringLiteral("stable")},
        {QStringLiteral("publishedAtIso"), QStringLiteral("2026-12-14T00:00:00Z")},
        {QStringLiteral("releaseNotes"), QStringLiteral("Test notes")},
        {QStringLiteral("artifacts"), QJsonArray{
            QJsonObject{
                {QStringLiteral("platform"), QStringLiteral("macos")},
                {QStringLiteral("arch"), QStringLiteral("arm64")},
                {QStringLiteral("format"), QStringLiteral("pkg")},
                {QStringLiteral("downloadUrl"), QStringLiteral("https://example.invalid/Quesail.pkg")},
                {QStringLiteral("sha256Hex"), QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")},
                {QStringLiteral("byteSize"), 12345},
            },
        }},
    };
    QString err;
    const ReleaseManifest parsed = parseReleaseManifest(QJsonDocument(obj).toJson(), &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(parsed.version, QStringLiteral("0.59.95"));
    QCOMPARE(parsed.artifacts.size(), 1);
    QCOMPARE(parsed.artifacts.at(0).sha256Hex.size(), 64);
}

void SecurityLoggingTest::liveDatabaseIntegrationFromEnv() {
    struct DbEnvTarget {
        const char *label;
        DatabaseKind kind;
        int defaultPort;
        const char *hostEnv;
        const char *portEnv;
        const char *dbEnv;
        const char *userEnv;
        const char *passEnv;
        const char *paramSql;
    };
    const DbEnvTarget targets[] = {
        {"postgresql", DatabaseKind::PostgreSQL, 5432, "QUESAIL_CI_PG_HOST", "QUESAIL_CI_PG_PORT",
         "QUESAIL_CI_PG_DB", "QUESAIL_CI_PG_USER", "QUESAIL_CI_PG_PASSWORD",
         "SELECT id, val FROM quesail_ci_tx WHERE val = $1;"},
        {"mysql", DatabaseKind::MySQL, 3306, "QUESAIL_CI_MYSQL_HOST", "QUESAIL_CI_MYSQL_PORT",
         "QUESAIL_CI_MYSQL_DB", "QUESAIL_CI_MYSQL_USER", "QUESAIL_CI_MYSQL_PASSWORD",
         "SELECT id, val FROM quesail_ci_tx WHERE val = ?;"},
    };

    int ranCount = 0;
    QueryService service;
    for (const auto &target : targets) {
        const QString host = qEnvironmentVariable(target.hostEnv).trimmed();
        if (host.isEmpty())
            continue;
        ++ranCount;

        ConnectionProfile profile;
        profile.id = QStringLiteral("ci-%1").arg(QLatin1String(target.label));
        profile.name = profile.id;
        profile.driver = target.kind;
        profile.host = host;
        bool okPort = false;
        const int envPort = qEnvironmentVariable(target.portEnv).toInt(&okPort);
        profile.port = okPort && envPort > 0 ? envPort : target.defaultPort;
        profile.database = qEnvironmentVariable(target.dbEnv);
        profile.user = qEnvironmentVariable(target.userEnv);
        profile.password = qEnvironmentVariable(target.passEnv);
        profile.tls = false;

        // 1. Wrong password test + zero password leak check.
        ConnectionProfile bad = profile;
        bad.password = QStringLiteral("WrongCiPass!#87654");
        const auto badOutcome = testConnectionSync(service, bad, 15000);
        QVERIFY(!badOutcome.result.error.trimmed().isEmpty());
        const QString scrubbedErr = redactSecrets(badOutcome.result.error, {bad.password});
        QVERIFY(!scrubbedErr.contains(bad.password));

        // 2. Valid credentials + SELECT 1.
        const QString sessionId = QStringLiteral("ci-session-%1").arg(QLatin1String(target.label));
        const auto pingOut = runQuerySync(service, profile, QStringLiteral("SELECT 1;"), {sessionId}, 15000);
        QVERIFY2(pingOut.result.error.isEmpty(), qPrintable(pingOut.result.error));
        QCOMPARE(pingOut.result.rows.size(), 1);
        QCOMPARE(pingOut.result.rows.at(0).at(0).toInt(), 1);

        // 3. Transaction commit & rollback + parameterized query + cleanup.
        const auto dropCleanup = qScopeGuard([&] {
            runQuerySync(service, profile, QStringLiteral("DROP TABLE IF EXISTS quesail_ci_tx;"), {sessionId}, 10000);
        });

        const auto ddlOut = runQuerySync(
            service, profile,
            QStringLiteral("DROP TABLE IF EXISTS quesail_ci_tx;"
                           "CREATE TABLE quesail_ci_tx (id INT PRIMARY KEY, val VARCHAR(64));"),
            {sessionId}, 15000);
        QCOMPARE(ddlOut.executedStatements, 2);
        QVERIFY2(ddlOut.result.error.isEmpty(), qPrintable(ddlOut.result.error));

        const auto txCommit = runQuerySync(
            service, profile,
            QStringLiteral("BEGIN; INSERT INTO quesail_ci_tx (id, val) VALUES (1, 'committed'); COMMIT;"),
            {sessionId}, 15000);
        QCOMPARE(txCommit.executedStatements, 3);
        QVERIFY2(txCommit.result.error.isEmpty(), qPrintable(txCommit.result.error));

        const auto txRollback = runQuerySync(
            service, profile,
            QStringLiteral("BEGIN; INSERT INTO quesail_ci_tx (id, val) VALUES (2, 'rolled_back'); ROLLBACK;"),
            {sessionId}, 15000);
        QCOMPARE(txRollback.executedStatements, 3);
        QVERIFY2(txRollback.result.error.isEmpty(), qPrintable(txRollback.result.error));

        const auto countOut = runQuerySync(
            service, profile, QStringLiteral("SELECT COUNT(*) FROM quesail_ci_tx;"), {sessionId}, 15000);
        QVERIFY2(countOut.result.error.isEmpty(), qPrintable(countOut.result.error));
        QCOMPARE(countOut.result.rows.at(0).at(0).toInt(), 1);

        const QString paramSql = QString::fromLatin1(target.paramSql);
        const QueryParameterPlan livePlan = inspectQueryParameters(target.kind, paramSql, profile.database, {});
        QCOMPARE(livePlan.parameters.size(), 1);
        QueryExecutionOptions paramOpts;
        paramOpts.sessionId = sessionId;
        paramOpts.bindings = bindQueryParameters(livePlan, {QVariant(QStringLiteral("committed"))});
        const auto paramOut = runQuerySync(service, profile, paramSql, paramOpts, 15000);
        QVERIFY2(paramOut.result.error.isEmpty(), qPrintable(paramOut.result.error));
        QCOMPARE(paramOut.result.rows.size(), 1);
        QCOMPARE(paramOut.result.rows.at(0).at(0).toInt(), 1);
    }

    if (ranCount == 0)
        QSKIP("Set QUESAIL_CI_PG_HOST or QUESAIL_CI_MYSQL_HOST to run live container integration checks.");
}

void SecurityLoggingTest::terminateAndUnhandledExceptionReportRedactsSecrets() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString logDir = tempDir.filePath(QStringLiteral("crash-logs"));
    const QString secret = QStringLiteral("CrashSecret#889900");

    const auto cleanup = qScopeGuard([] {
        clearRedactedSecrets();
    });
    registerRedactedSecret(secret);

    QVERIFY(installCrashHandler(logDir, QStringLiteral("0.61.0-test")));
    QCOMPARE(crashReportDirectory(), QFileInfo(logDir).absoluteFilePath());

    QVERIFY(recordUnhandledExceptionReport(
        QStringLiteral("UnitTest"),
        QStringLiteral("std::runtime_error"),
        QStringLiteral("failed connect postgres://alice:%1@db.internal:5432/prod").arg(secret)));

    const QString crashFile = QDir(crashReportDirectory()).filePath(QStringLiteral("crash-report.log"));
    QFile f(crashFile);
    QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString contents = QString::fromUtf8(f.readAll());
    QVERIFY(contents.contains(QLatin1String("=== Quesail Unhandled C++ Exception ===")));
    QVERIFY(contents.contains(QLatin1String("Source: UnitTest")));
    QVERIFY(contents.contains(QLatin1String("Exception: std::runtime_error")));
    QVERIFY(contents.contains(QLatin1String("What: ")));
    QVERIFY(!contents.contains(secret));
    QVERIFY(contents.contains(QLatin1String("[redacted]")));
}

void SecurityLoggingTest::driverIsolationInterfaceRemainsInProcessByDefault() {
    resetNativeDriverIsolationHost();
    const auto resetGuard = qScopeGuard([] { resetNativeDriverIsolationHost(); });

    QCOMPARE(classifyNativeDriverRisk(DatabaseKind::SQLServer), DriverCrashRisk::HighNativeLibrary);
    QCOMPARE(classifyNativeDriverRisk(DatabaseKind::Oracle), DriverCrashRisk::HighNativeLibrary);
    QCOMPARE(classifyNativeDriverRisk(DatabaseKind::PostgreSQL), DriverCrashRisk::Moderate);
    QCOMPARE(classifyNativeDriverRisk(DatabaseKind::SQLite), DriverCrashRisk::Low);
    QCOMPARE(classifyNativeDriverRisk(DatabaseKind::Dameng), DriverCrashRisk::Low);

    for (const DatabaseKind kind : {DatabaseKind::SQLServer, DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::SQLite}) {
        ConnectionProfile profile;
        profile.driver = kind;
        const DriverIsolationDescriptor desc = describeDriverIsolation(profile);
        QCOMPARE(desc.effectiveMode, DriverIsolationMode::InProcess);
        QVERIFY(!desc.outOfProcessImplemented);
        QCOMPARE(desc.hostId, QStringLiteral("in-process"));
    }

    ConnectionProfile oracleProfile;
    oracleProfile.driver = DatabaseKind::Oracle;
    bool factoryInvoked = false;
    auto db = openNativeDriverWithIsolationSeam(oracleProfile, [&]() -> std::unique_ptr<Database> {
        factoryInvoked = true;
        return nullptr;
    });
    QVERIFY(factoryInvoked);
    QVERIFY(!db);

    class MockHost final : public NativeDriverIsolationHost {
    public:
        QString hostId() const override { return QStringLiteral("mock-host"); }
        bool supports(DatabaseKind kind) const override { return kind == DatabaseKind::Oracle; }
        bool isOutOfProcess() const override { return false; }
        std::unique_ptr<Database> openSession(
            const ConnectionProfile &,
            const std::function<std::unique_ptr<Database>()> &inProcessFactory) override {
            ++calls;
            return inProcessFactory ? inProcessFactory() : nullptr;
        }
        int calls = 0;
    };
    auto mock = std::make_shared<MockHost>();
    registerNativeDriverIsolationHost(mock);
    QCOMPARE(describeDriverIsolation(oracleProfile).hostId, QStringLiteral("mock-host"));
    factoryInvoked = false;
    db = openNativeDriverWithIsolationSeam(oracleProfile, [&]() -> std::unique_ptr<Database> {
        factoryInvoked = true;
        return nullptr;
    });
    QCOMPARE(mock->calls, 1);
    QVERIFY(factoryInvoked);
}

void SecurityLoggingTest::safeResultCatchesExceptionsWithoutThrowing() {
    const auto okRes = catchToSafeResult([]() { return 42; });
    QVERIFY(okRes.ok);
    QCOMPARE(okRes.value, 42);
    QVERIFY(okRes.error.isEmpty());

    const auto stdErr = catchToSafeResult([]() -> QString {
        throw std::runtime_error("boom");
    });
    QVERIFY(!stdErr.ok);
    QCOMPARE(stdErr.error, QStringLiteral("boom"));

    const auto nonStdErr = catchToSafeResult([]() -> void {
        throw 123;
    });
    QVERIFY(!nonStdErr.ok);
    QVERIFY(!nonStdErr.error.isEmpty());
}

QTEST_MAIN(SecurityLoggingTest)
#include "security_logging_test.moc"
