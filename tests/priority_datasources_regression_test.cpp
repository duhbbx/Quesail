#include "../src/core/data_edit_policy.hpp"
#include "quesail/catalog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/document_data_generation.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/search_index.hpp"
#include "quesail/tablespaces.hpp"
#include "sqlite_fixture.hpp"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>
#include <QtTest>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <type_traits>
#ifdef QUESAIL_TEST_HAS_DUCKDB
#include <duckdb.h>
#endif

using namespace quesail;

namespace {

QVector<DatabaseKind> priorityDatasources() {
    return {
        DatabaseKind::PostgreSQL,
        DatabaseKind::MySQL,
        DatabaseKind::Oracle,
        DatabaseKind::SQLServer,
        DatabaseKind::Dameng,
        DatabaseKind::Kingbase,
        DatabaseKind::OceanBase,
        DatabaseKind::ClickHouse,
        DatabaseKind::Redis,
        DatabaseKind::Elasticsearch,
        DatabaseKind::Kafka,
        DatabaseKind::MongoDb,
    };
}

std::optional<ConnectionProfile> loadLiveProfileFromEnv(const char *prefix,
                                                        DatabaseKind kind,
                                                        int defaultPort,
                                                        const QString &defaultUser = {}) {
    const QByteArray portVar = QByteArray(prefix) + "_PORT";
    bool ok = false;
    const int port = qEnvironmentVariableIntValue(portVar.constData(), &ok);
    if (!ok || port <= 0)
        return std::nullopt;

    ConnectionProfile profile;
    profile.id = QStringLiteral("live-%1").arg(QString::fromLatin1(prefix).toLower());
    profile.name = QStringLiteral("Live Regression %1").arg(QString::fromLatin1(prefix));
    profile.driver = kind;
    profile.host = qEnvironmentVariable((QByteArray(prefix) + "_HOST").constData(), QStringLiteral("127.0.0.1"));
    profile.port = port > 0 ? port : defaultPort;
    profile.user = qEnvironmentVariable((QByteArray(prefix) + "_USER").constData(), defaultUser);
    profile.password = qEnvironmentVariable((QByteArray(prefix) + "_PASSWORD").constData());
    profile.database = qEnvironmentVariable((QByteArray(prefix) + "_DB").constData());
    profile.mongoAuthDatabase = qEnvironmentVariable((QByteArray(prefix) + "_AUTH_DB").constData());
    profile.jdbcDriverJar = qEnvironmentVariable((QByteArray(prefix) + "_JAR").constData());
    profile.tls = qEnvironmentVariableIntValue((QByteArray(prefix) + "_TLS").constData()) == 1;
    profile.ssl.caFile = qEnvironmentVariable((QByteArray(prefix) + "_CA").constData());
    profile.credentialSource = profile.password.isEmpty()
                                   ? CredentialSource::Passwordless
                                   : CredentialSource::Prompt;
    profile.advanced.connectTimeout = 5;
    profile.advanced.readTimeout = 15;
    profile.advanced.writeTimeout = 10;
    return profile;
}

void verifyLiveRelationalBoundaries(const ConnectionProfile &profile,
                                    const QString &createTableSql,
                                    const QString &insertSeedSql,
                                    const QString &selectLargeSql,
                                    const QString &selectLobSql,
                                    const QString &selectSpecialTypesSql,
                                    const QString &slowQuerySql,
                                    const QString &cleanupSql) {
    if (!availableDrivers().contains(profile.driver))
        QSKIP("Requested driver is not compiled/enabled in this build.");

    auto db = connectDatabase(profile);
    QVERIFY(db != nullptr);
    QVERIFY(db->healthy());

    const auto cancel = cancellation();
    auto execChecked = [&](const QString &sql, QueryLimits limits = {}) -> QueryResult {
        try {
            return db->execute(sql, limits, cancel);
        } catch (const std::exception &e) {
            QueryResult res;
            res.error = QString::fromUtf8(e.what());
            return res;
        }
    };

    (void)execChecked(cleanupSql);
    if (!createTableSql.isEmpty()) {
        const auto created = execChecked(createTableSql);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
    }
    if (!insertSeedSql.isEmpty()) {
        const auto seeded = execChecked(insertSeedSql);
        QVERIFY2(seeded.error.isEmpty(), qPrintable(seeded.error));
    }

    // 1. Bounded large result truncation
    QueryLimits rowCap;
    rowCap.maxRows = 5;
    const auto capped = execChecked(selectLargeSql, rowCap);
    QVERIFY2(capped.error.isEmpty(), qPrintable(capped.error));
    QCOMPARE(capped.rows.size(), 5);
    QVERIFY(capped.truncated);

    // 2. Bounded LOB / large-cell truncation
    QueryLimits cellCap;
    cellCap.maxRows = 5;
    cellCap.maxCellBytes = 64;
    const auto lob = execChecked(selectLobSql, cellCap);
    QVERIFY2(lob.error.isEmpty(), qPrintable(lob.error));
    QVERIFY(!lob.rows.isEmpty());
    QVERIFY(lob.cellTruncated);
    const QVariant &lobTextCell = lob.rows.first().first();
    if (lobTextCell.userType() == QMetaType::QByteArray) {
        QVERIFY(lobTextCell.toByteArray().size() <= 64);
    } else {
        const QString truncText = lobTextCell.toString();
        QVERIFY(!truncText.contains(QChar(0xFFFD)));
        const qsizetype maxUtf8 = truncText.contains(QStringLiteral("[已截断]")) ? 64 + 24 : 64;
        QVERIFY2(truncText.toUtf8().size() <= maxUtf8, qPrintable(QString::number(truncText.toUtf8().size())));
    }
    if (lob.rows.first().size() >= 2)
        QVERIFY(lob.rows.first().at(1).toByteArray().size() <= 64);

    // 3. Special types, 64-bit integer precision, NULL and UTF-8 CJK/emoji
    const auto special = execChecked(selectSpecialTypesSql);
    QVERIFY2(special.error.isEmpty(), qPrintable(special.error));
    QVERIFY(!special.rows.isEmpty());
    QVERIFY(special.rows.first().at(0).toLongLong() >= 9007199254740993LL);
    QVERIFY(special.rows.first().at(1).toString().contains(QStringLiteral("_中文")));
    if (special.rows.first().size() >= 3)
        QVERIFY(special.rows.first().at(2).isNull());

    // 4. Read-only connection profile rejects DML/DDL (or rejects client readOnly when server-side RO account is required)
    ConnectionProfile readOnlyProfile = profile;
    readOnlyProfile.readOnly = true;
    if (profile.driver == DatabaseKind::SQLServer || profile.driver == DatabaseKind::Oracle) {
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, (void)connectDatabase(readOnlyProfile));
    } else {
        auto roDb = connectDatabase(readOnlyProfile);
        QVERIFY(roDb != nullptr);
        QueryResult rejected;
        try {
            rejected = roDb->execute(QStringLiteral("CREATE TABLE quesail_ro_should_fail(id INT)"), {}, cancel);
        } catch (const std::exception &e) {
            rejected.error = QString::fromUtf8(e.what());
        }
        QVERIFY(!rejected.error.isEmpty());
    }

    if (!profile.password.isEmpty()) {
        ConnectionProfile badAuth = profile;
        badAuth.password = QStringLiteral("invalid_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
        QVERIFY_THROWS_EXCEPTION(std::exception, (void)connectDatabase(badAuth));
    }

    // 5. Cancellation and clean session reuse (when slowQuerySql provided)
    if (!slowQuerySql.isEmpty()) {
        const auto cancelToken = cancellation();
        QTimer::singleShot(150, nullptr, [cancelToken] { cancelToken->store(true); });
        QElapsedTimer cancelTimer;
        cancelTimer.start();
        auto future = std::async(std::launch::async, [&] {
            try {
                return db->execute(slowQuerySql, {}, cancelToken);
            } catch (const std::exception &e) {
                QueryResult res;
                res.error = QString::fromUtf8(e.what());
                res.cancelled = cancelToken->load();
                return res;
            }
        });
        while (future.wait_for(std::chrono::milliseconds(20)) != std::future_status::ready)
            QCoreApplication::processEvents();
        const QueryResult aborted = future.get();
        QVERIFY(aborted.cancelled || !aborted.error.isEmpty());
        QVERIFY2(cancelTimer.elapsed() < 3500, "Cancellation should abort well before slow query completes.");

        if (profile.driver == DatabaseKind::PostgreSQL || profile.driver == DatabaseKind::Kingbase) {
            QVERIFY(db->healthy());
        } else if (!db->healthy()) {
            db = connectDatabase(profile);
            QVERIFY(db != nullptr && db->healthy());
        }

        QueryResult recovered;
        try {
            recovered = db->execute(QStringLiteral("SELECT 1"), {}, cancellation());
        } catch (const std::exception &e) {
            recovered.error = QString::fromUtf8(e.what());
        }
        QVERIFY2(recovered.error.isEmpty(), qPrintable(recovered.error));
    }

    (void)execChecked(cleanupSql);
}

struct WorkerRunner {
    std::mutex mu;
    std::condition_variable cv;
    std::function<void()> task;
    bool hasTask = false;
    bool stop = false;
    bool done = false;
    std::thread th;
    WorkerRunner() : th([this] {
        for (;;) {
            std::function<void()> fn;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [&] { return hasTask || stop; });
                if (stop && !hasTask)
                    return;
                fn = std::move(task);
                hasTask = false;
            }
            fn();
            {
                std::lock_guard<std::mutex> lk(mu);
                done = true;
            }
            cv.notify_all();
        }
    }) {}
    ~WorkerRunner() {
        {
            std::lock_guard<std::mutex> lk(mu);
            stop = true;
        }
        cv.notify_all();
        if (th.joinable())
            th.join();
    }
    void runVoid(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lk(mu);
            done = false;
            task = std::move(fn);
            hasTask = true;
        }
        cv.notify_all();
        for (;;) {
            QCoreApplication::processEvents();
            {
                std::unique_lock<std::mutex> lk(mu);
                if (cv.wait_for(lk, std::chrono::milliseconds(5), [&] { return done; }))
                    break;
            }
        }
    }
};

} // namespace

class PriorityDatasourcesRegressionTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void priorityDialectSafetyAndEditBoundaries();
    void sqliteAndDuckDbBoundedResultsLobCancellation();
    void elasticsearchHttpLoopbackBoundaryRegression();
    void clickHouseBoundariesAndSafeCatalogSettings();
    void mongoDbDocumentCommandAndFormattingBoundaries();

    // Opt-in live container / instance boundary suites (QSKIP unless QUESAIL_LIVE_* is configured).
    void livePostgreSqlBoundaries();
    void liveMySqlBoundaries();
    void liveOracleBoundaries();
    void liveSqlServerBoundaries();
    void liveDamengBoundaries();
    void liveKingbaseBoundaries();
    void liveOceanBaseBoundaries();
    void liveClickHouseBoundaries();
    void liveRedisBoundaries();
    void liveElasticsearchBoundaries();
    void liveKafkaBoundaries();
    void liveMongoDbBoundaries();
};

void PriorityDatasourcesRegressionTest::initTestCase() {
    // Align AppLocalDataLocation so downloaded JDBC drivers/Java runtimes under Quesail/Quesail are discoverable.
    QCoreApplication::setOrganizationName(QStringLiteral("Quesail"));
    QCoreApplication::setApplicationName(QStringLiteral("Quesail"));
}

void PriorityDatasourcesRegressionTest::priorityDialectSafetyAndEditBoundaries() {
    const QVector<DatabaseKind> targets = priorityDatasources();
    QCOMPARE(targets.size(), 12);

    const QVector<MultiTargetSqlTarget> roTarget = {
        {QStringLiteral("conn-ro"), QStringLiteral("app"), /*readOnly=*/true, /*isProduction=*/true},
    };
    const QVector<MultiTargetSqlTarget> rwProdTarget = {
        {QStringLiteral("conn-prod"), QStringLiteral("app"), /*readOnly=*/false, /*isProduction=*/true},
    };

    for (const DatabaseKind kind : targets) {
        QVERIFY(!databaseKindKey(kind).isEmpty());
        QVERIFY(!databaseKindName(kind).isEmpty());

        const auto &policy = dataEditDialectPolicy(kind);
        if (kind == DatabaseKind::Redis || kind == DatabaseKind::Elasticsearch ||
            kind == DatabaseKind::Kafka || kind == DatabaseKind::MongoDb) {
            QVERIFY(!policy.supportsDirectTableEditing);
        } else if (kind == DatabaseKind::ClickHouse) {
            QVERIFY(!policy.supportsDirectTableEditing);
        } else {
            // PostgreSQL, MySQL, Oracle, SQLServer, Dameng, Kingbase, OceanBase
            QVERIFY(policy.supportsDirectTableEditing);
            QVERIFY(policy.supportsTableBrowsing);
        }

        if (kind == DatabaseKind::Redis || kind == DatabaseKind::Elasticsearch ||
            kind == DatabaseKind::Kafka || kind == DatabaseKind::MongoDb)
            continue;

        // Multi-target guard blocks writes on read-only & unconfirmed production connections
        const auto roPlan = planMultiDatabaseSqlExecution(
            kind, QStringLiteral("DELETE FROM audit_events;"), roTarget, /*allowProductionWrites=*/true);
        QVERIFY(!roPlan.allowed);
        QCOMPARE(roPlan.blockedTargets, 1);

        const auto prodPlan = planMultiDatabaseSqlExecution(
            kind, QStringLiteral("DROP TABLE orders;"), rwProdTarget, /*allowProductionWrites=*/false);
        QVERIFY(!prodPlan.allowed);

        // Query safety flags unfiltered DELETE / always-true predicate across relational & ClickHouse SQL
        QuerySafetyPolicy safetyPolicy;
        const auto findings = inspectQuerySafety(
            kind, QStringLiteral("DELETE FROM orders WHERE 1 = 1;"), safetyPolicy, cancellation());
        QVERIFY2(!findings.isEmpty(), qPrintable(databaseKindKey(kind)));
        QVERIFY(findings.first().risk != QueryRisk::None);

        // Identifier escaping round-trip never drops backticks/quotes/brackets
        const QString escaped = quoteIdentifier(QStringLiteral("col\"a`b]c"), kind);
        QVERIFY(!escaped.isEmpty());
        QVERIFY(escaped.size() > QStringLiteral("col\"a`b]c").size());
    }

    // Read-only Redis/Kafka/ES guards and bounded value helpers
    QVERIFY(!isRedisReadCommand(parseRedisCommand(QStringLiteral("FLUSHDB")).arguments));
    QVERIFY(!isRedisReadCommand(parseRedisCommand(QStringLiteral("SET k v")).arguments));
    QVERIFY(isRedisReadCommand(parseRedisCommand(QStringLiteral("GET k")).arguments));
    QCOMPARE(classifyRedisConsoleCommand(parseRedisCommand(QStringLiteral("FLUSHDB"))),
             RedisConsoleCommand::FlushDatabase);
    QVERIFY(clampRedisScanMaxKeysLimit(10000000) < 10000000);
    const auto bitmap = formatBoundedRedisBitmapPreview(QByteArray(8192, '\x55'), /*maxPreviewBytes=*/64);
    QVERIFY(bitmap.truncated);
    QVERIFY(!buildRedisBoundedStringPreviewCommand(QStringLiteral("bigkey"), 1024 * 1024, 65536).isEmpty());

    // MongoDB command safety flags unfiltered multi-deletes and collection drops
    const auto mongoNoFilter = inspectQuerySafety(
        DatabaseKind::MongoDb,
        QStringLiteral(R"({"delete":"orders","deletes":[{"q":{},"limit":0}]})"),
        QuerySafetyPolicy{}, cancellation());
    QVERIFY(!mongoNoFilter.isEmpty());
    QCOMPARE(mongoNoFilter.first().risk, QueryRisk::NoFilter);

    const auto mongoDrop = inspectQuerySafety(
        DatabaseKind::MongoDb,
        QStringLiteral(R"({"drop":"orders"})"),
        QuerySafetyPolicy{}, cancellation());
    QVERIFY(!mongoDrop.isEmpty());
    QCOMPARE(mongoDrop.first().risk, QueryRisk::Destructive);
}

void PriorityDatasourcesRegressionTest::sqliteAndDuckDbBoundedResultsLobCancellation() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString dbPath = quesail::test::sqliteFixture(tempDir.path());

    ConnectionProfile rw;
    rw.id = QStringLiteral("priority-sqlite-rw");
    rw.driver = DatabaseKind::SQLite;
    rw.database = dbPath;
    auto db = connectDatabase(rw);
    QVERIFY(db != nullptr && db->healthy());

    const auto cancel = cancellation();
    QVERIFY(db->execute(
        QStringLiteral("CREATE TABLE lob_and_types("
                       "id INTEGER PRIMARY KEY, big_num INTEGER, label TEXT, raw_bytes BLOB, empty_str TEXT, null_val TEXT)"),
        {}, cancel).error.isEmpty());

    const QString largeText = QStringLiteral("测试文本_") + QString(4096, QLatin1Char('x'));
    const QByteArray largeBlob(4096, 'Z');
    const qint64 exactBig = 9007199254740993LL;
    const QString unicodeText = QString::fromUtf8("中文_日本語_한국어_🚀_Quote's");

    const auto ins = db->executeBound(
        QStringLiteral("INSERT INTO lob_and_types(id, big_num, label, raw_bytes, empty_str, null_val) VALUES (?, ?, ?, ?, ?, ?)"),
        {1, exactBig, largeText, largeBlob, QStringLiteral(""), QVariant()},
        {}, cancel);
    QVERIFY2(ins.error.isEmpty(), qPrintable(ins.error));

    const auto ins2 = db->executeBound(
        QStringLiteral("INSERT INTO lob_and_types(id, big_num, label, raw_bytes, empty_str, null_val) VALUES (?, ?, ?, ?, ?, ?)"),
        {2, -9007199254740993LL, unicodeText, QByteArray::fromHex("00ff7f80"), QStringLiteral("ok"), QVariant()},
        {}, cancel);
    QVERIFY2(ins2.error.isEmpty(), qPrintable(ins2.error));

    // 1. Row-count truncation on sqlite fixture's 100k-row `orders` table
    QueryLimits rowCap;
    rowCap.maxRows = 25;
    const auto orders = db->execute(QStringLiteral("SELECT id, order_no FROM orders ORDER BY id"), rowCap, cancel);
    QVERIFY2(orders.error.isEmpty(), qPrintable(orders.error));
    QCOMPARE(orders.rows.size(), 25);
    QVERIFY(orders.truncated);

    // 2. Cell byte truncation + valid UTF-8 preservation on multi-byte characters
    QueryLimits lobCap;
    lobCap.maxRows = 10;
    lobCap.maxCellBytes = 128;
    const auto lobRes = db->execute(QStringLiteral("SELECT label, raw_bytes FROM lob_and_types WHERE id = 1"), lobCap, cancel);
    QVERIFY2(lobRes.error.isEmpty(), qPrintable(lobRes.error));
    QCOMPARE(lobRes.rows.size(), 1);
    QVERIFY(lobRes.cellTruncated);
    const QString truncLabel = lobRes.rows.first().at(0).toString();
    QVERIFY(truncLabel.contains(QStringLiteral("[已截断]")));
    QVERIFY(truncLabel.toUtf8().size() <= 160);
    QVERIFY(!truncLabel.contains(QChar(0xFFFD)));
    QCOMPARE(lobRes.rows.first().at(1).toByteArray().size(), 128);

    // Multi-byte UTF-8 boundary truncation must never emit U+FFFD replacement characters
    QueryLimits utf8Cap;
    utf8Cap.maxRows = 5;
    utf8Cap.maxCellBytes = 64;
    const auto utf8MidCut = db->executeBound(
        QStringLiteral("SELECT ?"), {QString(40, QChar(0x4E2D))}, utf8Cap, cancel);
    QVERIFY2(utf8MidCut.error.isEmpty(), qPrintable(utf8MidCut.error));
    QVERIFY(utf8MidCut.cellTruncated);
    const QString utf8CutText = utf8MidCut.rows.first().first().toString();
    QVERIFY(utf8CutText.contains(QStringLiteral("[已截断]")));
    QVERIFY(!utf8CutText.contains(QChar(0xFFFD)));

    // 3. 64-bit integer precision, Unicode, empty vs NULL distinction
    const auto exactRes = db->execute(QStringLiteral("SELECT big_num, label, empty_str, null_val FROM lob_and_types ORDER BY id"), {}, cancel);
    QVERIFY2(exactRes.error.isEmpty(), qPrintable(exactRes.error));
    QCOMPARE(exactRes.rows.size(), 2);
    QCOMPARE(exactRes.rows.at(0).at(0).toLongLong(), exactBig);
    QCOMPARE(exactRes.rows.at(0).at(2).toString(), QStringLiteral(""));
    QVERIFY(!exactRes.rows.at(0).at(2).isNull());
    QVERIFY(exactRes.rows.at(0).at(3).isNull());
    QCOMPARE(exactRes.rows.at(1).at(0).toLongLong(), -9007199254740993LL);
    QCOMPARE(exactRes.rows.at(1).at(1).toString(), unicodeText);

    // 4. Read-only mode blocks writes
    ConnectionProfile ro = rw;
    ro.readOnly = true;
    auto roDb = connectDatabase(ro);
    QVERIFY(roDb != nullptr);
    const auto roWrite = roDb->execute(QStringLiteral("INSERT INTO lob_and_types(id) VALUES (999)"), {}, cancel);
    QVERIFY(!roWrite.error.isEmpty());

    // 5. Mid-query cancellation aborts large scan & session stays reusable
    const auto cancelToken = cancellation();
    std::thread canceller([cancelToken] {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        cancelToken->store(true);
    });
    const auto cancelledRes = db->execute(
        QStringLiteral("WITH RECURSIVE cnt(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM cnt WHERE x<200000000) "
                       "SELECT count(*) FROM cnt"),
        {}, cancelToken);
    canceller.join();
    QVERIFY(cancelledRes.cancelled || !cancelledRes.error.isEmpty());
    QVERIFY(db->healthy());
    const auto reuse = db->execute(QStringLiteral("SELECT count(*) FROM customers"), {}, cancellation());
    QVERIFY2(reuse.error.isEmpty(), qPrintable(reuse.error));
    QCOMPARE(reuse.rows.first().first().toInt(), 240);

#ifdef QUESAIL_TEST_HAS_DUCKDB
    ConnectionProfile duck;
    duck.driver = DatabaseKind::DuckDb;
    duck.database = QDir(tempDir.path()).filePath(QStringLiteral("priority-duck.duckdb"));
    {
        duckdb_database rawDb = nullptr;
        duckdb_connection rawConn = nullptr;
        QCOMPARE(duckdb_open(duck.database.toUtf8().constData(), &rawDb), DuckDBSuccess);
        QCOMPARE(duckdb_connect(rawDb, &rawConn), DuckDBSuccess);
        QCOMPARE(duckdb_query(rawConn, "CREATE TABLE nums(i BIGINT, payload VARCHAR); "
                                       "INSERT INTO nums SELECT range, repeat('a', 512) FROM range(500);", nullptr),
                 DuckDBSuccess);
        duckdb_disconnect(&rawConn);
        duckdb_close(&rawDb);
    }
    auto ddb = connectDatabase(duck);
    QVERIFY(ddb != nullptr);
    QueryLimits dLimits;
    dLimits.maxRows = 12;
    dLimits.maxCellBytes = 64;
    const auto dRes = ddb->execute(QStringLiteral("SELECT i, payload FROM nums ORDER BY i"), dLimits, cancellation());
    QVERIFY2(dRes.error.isEmpty(), qPrintable(dRes.error));
    QCOMPARE(dRes.rows.size(), 12);
    QVERIFY(dRes.truncated);
    QVERIFY(dRes.cellTruncated);
#endif
}

void PriorityDatasourcesRegressionTest::elasticsearchHttpLoopbackBoundaryRegression() {
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    enum class Mode { Normal, Unauthorized, SlowTimeout };
    Mode serverMode = Mode::Normal;
    QByteArray observedAuthHeader;

    connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            auto reqBuf = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, reqBuf, &serverMode, &observedAuthHeader] {
                *reqBuf += socket->readAll();
                const int sep = reqBuf->indexOf("\r\n\r\n");
                if (sep < 0)
                    return;
                const QByteArray headers = reqBuf->left(sep);
                const QList<QByteArray> lines = headers.split('\n');
                const QByteArray firstLine = lines.isEmpty() ? QByteArray{} : lines.first().trimmed();
                for (const QByteArray &ln : lines) {
                    if (ln.toLower().startsWith("authorization:"))
                        observedAuthHeader = ln.mid(ln.indexOf(':') + 1).trimmed();
                }

                const auto sendHttp = [socket](int code, const QByteArray &statusText, const QByteArray &jsonBody) {
                    const QByteArray resp =
                        "HTTP/1.1 " + QByteArray::number(code) + " " + statusText + "\r\n"
                        "Content-Type: application/json\r\n"
                        "X-Elastic-Product: Elasticsearch\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(jsonBody.size()) + "\r\n\r\n" +
                        jsonBody;
                    socket->write(resp);
                    socket->disconnectFromHost();
                };

                if (serverMode == Mode::Unauthorized) {
                    sendHttp(403, "Forbidden", R"({"error":{"type":"security_exception","reason":"forbidden"}})");
                    return;
                }

                if (firstLine.startsWith("GET / ")) {
                    sendHttp(200, "OK", R"({"name":"node-1","tagline":"You Know, for Search","version":{"number":"8.11.3"}})");
                    return;
                }

                if (serverMode == Mode::SlowTimeout) {
                    QTimer::singleShot(3500, socket, [sendHttp] {
                        sendHttp(200, "OK", R"({"hits":{"hits":[]}})");
                    });
                    return;
                }

                if (firstLine.contains("/_cat/indices")) {
                    sendHttp(200, "OK",
                             R"([{"index":"orders-2026","uuid":"uuid123456","health":"green","status":"open","pri":"1","rep":"0","docs.count":"42","docs.deleted":"0","store.size":"4kb","pri.store.size":"4kb"}])");
                    return;
                }
                if (firstLine.startsWith("GET /_cluster/health")) {
                    sendHttp(200, "OK",
                             R"({"cluster_name":"es-loopback","status":"green","number_of_nodes":1,"active_shards":2,"unassigned_shards":0,"active_shards_percent_as_number":100.0})");
                    return;
                }
                if (firstLine.startsWith("GET /_cat/nodes")) {
                    sendHttp(200, "OK",
                             R"([{"name":"node-1","ip":"127.0.0.1","node.role":"cdfhilmrstw","master":"*","heap.percent":"35","ram.percent":"48","cpu":"4","load_1m":"0.20","disk.used_percent":"40.0","uptime":"1h","version":"8.11.3"}])");
                    return;
                }
                if (firstLine.startsWith("GET /_cat/shards")) {
                    sendHttp(200, "OK",
                             R"([{"index":"orders-2026","shard":"0","prirep":"p","state":"STARTED","docs":"42","store":"4kb","ip":"127.0.0.1","node":"node-1"}])");
                    return;
                }
                if (firstLine.startsWith("PUT /orders-2026/_doc/d1")) {
                    sendHttp(201, "Created", R"({"_index":"orders-2026","_id":"d1","_version":1,"result":"created"})");
                    return;
                }
                if (firstLine.startsWith("GET /orders-2026/_doc/d1")) {
                    sendHttp(200, "OK", R"({"_index":"orders-2026","_id":"d1","_version":1,"found":true,"_source":{"title":"Loopback Doc"}})");
                    return;
                }
                if (firstLine.startsWith("POST /orders-2026/_update/d1")) {
                    sendHttp(200, "OK", R"({"_index":"orders-2026","_id":"d1","_version":2,"result":"updated"})");
                    return;
                }
                if (firstLine.startsWith("DELETE /orders-2026/_doc/d1")) {
                    sendHttp(200, "OK", R"({"_index":"orders-2026","_id":"d1","_version":3,"result":"deleted"})");
                    return;
                }
                if (firstLine.startsWith("POST /orders-2026/_bulk")) {
                    sendHttp(200, "OK", R"({"took":4,"errors":false,"items":[{"index":{"_index":"orders-2026","_id":"b1","_version":1,"status":201}}]})");
                    return;
                }
                if (firstLine.startsWith("POST /_aliases")) {
                    sendHttp(200, "OK", R"({"acknowledged":true})");
                    return;
                }
                if (firstLine.startsWith("PUT /_index_template/logs_tmpl")) {
                    sendHttp(200, "OK", R"({"acknowledged":true})");
                    return;
                }
                if (firstLine.startsWith("GET /_index_template")) {
                    sendHttp(200, "OK", R"({"index_templates":[{"name":"logs_tmpl","index_template":{"index_patterns":["logs-*"],"priority":100}}]})");
                    return;
                }
                if (firstLine.startsWith("DELETE /_index_template/logs_tmpl")) {
                    sendHttp(200, "OK", R"({"acknowledged":true})");
                    return;
                }
                if (firstLine.startsWith("POST /orders-2026/_refresh")) {
                    sendHttp(200, "OK", R"({"_shards":{"total":1,"successful":1,"failed":0}})");
                    return;
                }

                if (firstLine.contains("/_search")) {
                    const QString bigText(2048, QLatin1Char('A'));
                    QJsonArray hits;
                    for (int i = 0; i < 6; ++i) {
                        QJsonObject srcObj{
                            {QStringLiteral("seq"), i},
                            {QStringLiteral("payload"), bigText},
                            {QStringLiteral("label"), QStringLiteral("中文文档_%1").arg(i)},
                        };
                        hits.append(QJsonObject{
                            {QStringLiteral("_id"), QStringLiteral("doc-%1").arg(i)},
                            {QStringLiteral("_source"), srcObj},
                        });
                    }
                    const QByteArray body = QJsonDocument(QJsonObject{
                        {QStringLiteral("hits"), QJsonObject{{QStringLiteral("hits"), hits}}}
                    }).toJson(QJsonDocument::Compact);
                    sendHttp(200, "OK", body);
                    return;
                }

                sendHttp(404, "Not Found", R"({"error":"unhandled route"})");
            });
        }
    });

    const QString epUser = QStringLiteral("es_reader");
    const QString epSecret = QStringLiteral("es_tok_") + QUuid::createUuid().toString(QUuid::Id128).left(8);

    ConnectionProfile es;
    es.id = QStringLiteral("loopback-es");
    es.driver = DatabaseKind::Elasticsearch;
    es.host = QStringLiteral("127.0.0.1");
    es.port = server.serverPort();
    es.user = epUser;
    es.password = epSecret;
    es.tls = false;
    es.advanced.connectTimeout = 3;
    es.advanced.readTimeout = 6;

    WorkerRunner worker;
    const auto runAsync = [&](Database &db, const QString &cmd, QueryLimits limits, const Cancellation &tok) {
        QueryResult out;
        worker.runVoid([&] { out = db.execute(cmd, limits, tok); });
        return out;
    };
    auto connectAsync = [&](const ConnectionProfile &p) {
        std::unique_ptr<Database> out;
        worker.runVoid([&] { out = connectDatabase(p); });
        return out;
    };

    auto db = connectAsync(es);
    QVERIFY(db != nullptr && db->healthy());
    QVERIFY(!observedAuthHeader.isEmpty());
    QCOMPARE(observedAuthHeader, searchServiceAuthorization(epUser, epSecret));

    // 1. Index catalog query
    const auto indicesRes = runAsync(*db, QStringLiteral(R"({"operation":"indices"})"), {}, cancellation());
    QVERIFY2(indicesRes.error.isEmpty(), qPrintable(indicesRes.error));
    QCOMPARE(indicesRes.rows.size(), 1);
    QCOMPARE(indicesRes.rows.first().at(0).toString(), QStringLiteral("orders-2026"));

    // 2. Search row truncation & large JSON document cell truncation
    QueryLimits searchCap;
    searchCap.maxRows = 2;
    searchCap.maxCellBytes = 128;
    const auto searchRes = runAsync(
        *db,
        QStringLiteral(R"({"operation":"search","index":"orders-2026","size":5,"query":{"match_all":{}}})"),
        searchCap, cancellation());
    QVERIFY2(searchRes.error.isEmpty(), qPrintable(searchRes.error));
    QCOMPARE(searchRes.rows.size(), 2);
    QVERIFY(searchRes.truncated);
    QVERIFY(searchRes.cellTruncated);

    // 3. Read-only mode blocks index creation/deletion
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        searchIndexChange(DatabaseKind::Elasticsearch, /*readOnly=*/true,
                          QJsonObject{{QStringLiteral("operation"), QStringLiteral("createIndex")},
                                      {QStringLiteral("index"), QStringLiteral("new-idx")},
                                      {QStringLiteral("body"), QJsonObject{}}}));
    ConnectionProfile esRo = es;
    esRo.readOnly = true;
    auto dbRo = connectAsync(esRo);
    const auto blockedMut = runAsync(
        *dbRo,
        QStringLiteral(R"({"operation":"createIndex","index":"new-idx","body":{}})"),
        {}, cancellation());
    QVERIFY(!blockedMut.error.isEmpty());

    // 4. Slow response cancellation & recovery
    serverMode = Mode::SlowTimeout;
    const auto slowCancel = cancellation();
    QTimer::singleShot(100, nullptr, [slowCancel] { slowCancel->store(true); });
    QElapsedTimer timer;
    timer.start();
    const auto cancelledSearch = runAsync(
        *db,
        QStringLiteral(R"({"operation":"search","index":"orders-2026","size":2,"query":{"match_all":{}}})"),
        {}, slowCancel);
    QVERIFY(cancelledSearch.cancelled || !cancelledSearch.error.isEmpty());
    QVERIFY2(timer.elapsed() < 2500, "Cancellation should abort well before server slow delay.");

    serverMode = Mode::Normal;
    const auto recovered = runAsync(*db, QStringLiteral(R"({"operation":"indices"})"), {}, cancellation());
    QVERIFY2(recovered.error.isEmpty(), qPrintable(recovered.error));
    QCOMPARE(recovered.rows.size(), 1);

    // 4b. Cluster telemetry, document CRUD, bulk, aliases, templates, refresh, and raw REST
    const auto healthRes = runAsync(*db, QStringLiteral(R"({"operation":"clusterHealth"})"), {}, cancellation());
    QVERIFY2(healthRes.error.isEmpty(), qPrintable(healthRes.error));
    QCOMPARE(healthRes.rows.first().at(1).toString(), QStringLiteral("green"));

    const auto nodesRes = runAsync(*db, QStringLiteral(R"({"operation":"nodes"})"), {}, cancellation());
    QVERIFY2(nodesRes.error.isEmpty(), qPrintable(nodesRes.error));
    QCOMPARE(nodesRes.rows.first().at(0).toString(), QStringLiteral("node-1"));

    const auto shardsRes = runAsync(*db, QStringLiteral(R"({"operation":"shards"})"), {}, cancellation());
    QVERIFY2(shardsRes.error.isEmpty(), qPrintable(shardsRes.error));
    QCOMPARE(shardsRes.rows.first().at(3).toString(), QStringLiteral("STARTED"));

    const auto putDoc = runAsync(*db, QStringLiteral(R"({"operation":"indexDocument","index":"orders-2026","id":"d1","body":{"title":"Loopback Doc"}})"), {}, cancellation());
    QVERIFY2(putDoc.error.isEmpty(), qPrintable(putDoc.error));
    QCOMPARE(putDoc.rows.first().at(3).toString(), QStringLiteral("created"));

    const auto getDoc = runAsync(*db, QStringLiteral(R"({"operation":"getDocument","index":"orders-2026","id":"d1"})"), {}, cancellation());
    QVERIFY2(getDoc.error.isEmpty(), qPrintable(getDoc.error));
    QCOMPARE(getDoc.rows.first().at(3).toString(), QStringLiteral("true"));

    const auto updDoc = runAsync(*db, QStringLiteral(R"({"operation":"updateDocument","index":"orders-2026","id":"d1","body":{"doc":{"title":"Updated"}}})"), {}, cancellation());
    QVERIFY2(updDoc.error.isEmpty(), qPrintable(updDoc.error));
    QCOMPARE(updDoc.rows.first().at(3).toString(), QStringLiteral("updated"));

    const auto delDoc = runAsync(*db, QStringLiteral(R"({"operation":"deleteDocument","index":"orders-2026","id":"d1"})"), {}, cancellation());
    QVERIFY2(delDoc.error.isEmpty(), qPrintable(delDoc.error));
    QCOMPARE(delDoc.rows.first().at(3).toString(), QStringLiteral("deleted"));

    const auto bulkRes = runAsync(*db, QStringLiteral(R"({"operation":"bulk","index":"orders-2026","actions":[{"action":"index","id":"b1","doc":{"title":"B1"}}]})"), {}, cancellation());
    QVERIFY2(bulkRes.error.isEmpty(), qPrintable(bulkRes.error));
    QCOMPARE(bulkRes.rows.first().at(2).toInt(), 1);
    QCOMPARE(bulkRes.rows.first().at(3).toInt(), 0);

    const auto aliasRes = runAsync(*db, QStringLiteral(R"({"operation":"updateAliases","body":{"actions":[{"add":{"index":"orders-2026","alias":"orders-live"}}]}})"), {}, cancellation());
    QVERIFY2(aliasRes.error.isEmpty(), qPrintable(aliasRes.error));

    const auto putTmpl = runAsync(*db, QStringLiteral(R"({"operation":"putIndexTemplate","name":"logs_tmpl","body":{"index_patterns":["logs-*"],"priority":100,"template":{}}})"), {}, cancellation());
    QVERIFY2(putTmpl.error.isEmpty(), qPrintable(putTmpl.error));
    const auto listTmpl = runAsync(*db, QStringLiteral(R"({"operation":"indexTemplates"})"), {}, cancellation());
    QVERIFY2(listTmpl.error.isEmpty(), qPrintable(listTmpl.error));
    QCOMPARE(listTmpl.rows.first().at(0).toString(), QStringLiteral("logs_tmpl"));
    const auto delTmpl = runAsync(*db, QStringLiteral(R"({"operation":"deleteIndexTemplate","name":"logs_tmpl","confirm":"logs_tmpl"})"), {}, cancellation());
    QVERIFY2(delTmpl.error.isEmpty(), qPrintable(delTmpl.error));

    const auto refRes = runAsync(*db, QStringLiteral(R"({"operation":"refreshIndex","index":"orders-2026"})"), {}, cancellation());
    QVERIFY2(refRes.error.isEmpty(), qPrintable(refRes.error));

    const auto restRes = runAsync(*db, QStringLiteral(R"({"operation":"rest","method":"GET","path":"/_cluster/health"})"), {}, cancellation());
    QVERIFY2(restRes.error.isEmpty(), qPrintable(restRes.error));
    QCOMPARE(restRes.rows.first().at(0).toInt(), 200);
    QVERIFY(restRes.rows.first().at(2).toString().contains(QStringLiteral("es-loopback")));
    QVERIFY(!runAsync(*dbRo, QStringLiteral(R"({"operation":"rest","method":"DELETE","path":"/orders-2026"})"), {}, cancellation()).error.isEmpty());

    // 5. Permission denied (HTTP 403) surfaces actionable error
    serverMode = Mode::Unauthorized;
    const auto denied = runAsync(*db, QStringLiteral(R"({"operation":"indices"})"), {}, cancellation());
    QVERIFY(!denied.error.isEmpty());

    worker.runVoid([&] {
        dbRo.reset();
        db.reset();
    });
}

void PriorityDatasourcesRegressionTest::clickHouseBoundariesAndSafeCatalogSettings() {
    const auto lim = applyClickHouseFetchLimit(QStringLiteral("SELECT number FROM system.numbers"), 100);
    QVERIFY(lim.limitApplied);
    QVERIFY(lim.sql.contains(QStringLiteral("LIMIT 100")));

    const auto alreadyLimited = applyClickHouseFetchLimit(QStringLiteral("SELECT 1 LIMIT 5 FORMAT JSON"), 100);
    QVERIFY(!alreadyLimited.limitApplied);
    QVERIFY(!alreadyLimited.skipReason.isEmpty());

    const QString safeSql = ensureClickHouseCatalogSafeSettings(QStringLiteral("SELECT name FROM system.tables"));
    QVERIFY(safeSql.contains(QStringLiteral("SETTINGS")));

    const QString httpErr = extractClickHouseHttpErrorMessage(
        500, QStringLiteral("Code: 60. DB::Exception: Table default.missing does not exist."),
        QStringLiteral("60"));
    QVERIFY(httpErr.contains(QStringLiteral("60")));
    QVERIFY(httpErr.contains(QStringLiteral("default.missing")));

    // Native driver handles already-cancelled token or unreachable local endpoint cleanly without crashing
    if (availableDrivers().contains(DatabaseKind::ClickHouse)) {
        QTcpServer closedPort;
        QVERIFY(closedPort.listen(QHostAddress::LocalHost, 0));
        const int unusedPort = closedPort.serverPort();
        closedPort.close();

        ConnectionProfile ch;
        ch.driver = DatabaseKind::ClickHouse;
        ch.host = QStringLiteral("127.0.0.1");
        ch.port = unusedPort;
        ch.user = QStringLiteral("default");
        ch.credentialSource = CredentialSource::Passwordless;
        ch.advanced.connectTimeout = 1;
        QVERIFY_THROWS_EXCEPTION(std::exception, (void)connectDatabase(ch));
    }
}

void PriorityDatasourcesRegressionTest::mongoDbDocumentCommandAndFormattingBoundaries() {
    // 1. parseDocumentCommand validation boundaries
    const auto emptyCmd = parseDocumentCommand(QStringLiteral("   \n\t "));
    QVERIFY(emptyCmd.error.isEmpty());
    QVERIFY(emptyCmd.name.isEmpty());

    const auto badJson = parseDocumentCommand(QStringLiteral("{bad"));
    QVERIFY(!badJson.error.isEmpty());

    const auto emptyObj = parseDocumentCommand(QStringLiteral("{}"));
    QVERIFY(!emptyObj.error.isEmpty());

    const auto missingCollection = parseDocumentCommand(QStringLiteral(R"({"find": ""})"));
    QVERIFY(!missingCollection.error.isEmpty());

    const auto badPipeline = parseDocumentCommand(QStringLiteral(R"({"aggregate":"orders","pipeline":{}})"));
    QVERIFY(!badPipeline.error.isEmpty());

    const auto badFilter = parseDocumentCommand(QStringLiteral(R"({"find":"orders","filter":[]})"));
    QVERIFY(!badFilter.error.isEmpty());

    const auto badUpdates = parseDocumentCommand(QStringLiteral(R"({"update":"orders","updates":{}})"));
    QVERIFY(!badUpdates.error.isEmpty());

    const auto badDeletes = parseDocumentCommand(QStringLiteral(R"({"delete":"orders","deletes":{}})"));
    QVERIFY(!badDeletes.error.isEmpty());

    const auto validFind = parseDocumentCommand(mongoCatalogCommand(QStringLiteral("find"), QStringLiteral("orders\"2026")));
    QVERIFY2(validFind.error.isEmpty(), qPrintable(validFind.error));
    QCOMPARE(validFind.name, QStringLiteral("find"));
    QCOMPARE(validFind.options.value(QStringLiteral("find")).toString(), QStringLiteral("orders\"2026"));

    const auto validDraft = parseDocumentCommand(mongoCommandDraft(QStringLiteral("createIndexes"), QStringLiteral("orders")));
    QVERIFY2(validDraft.error.isEmpty(), qPrintable(validDraft.error));
    QCOMPARE(validDraft.name, QStringLiteral("createIndexes"));

    QVERIFY(isSystemMongoDatabase(QStringLiteral("admin")));
    QVERIFY(isSystemMongoDatabase(QStringLiteral("Local")));
    QVERIFY(!isSystemMongoDatabase(QStringLiteral("quesail_app")));
    QVERIFY(isValidMongoCollectionName(QStringLiteral("orders_2026")));
    QVERIFY(!isValidMongoCollectionName(QStringLiteral("system.users")));
    QVERIFY(!isValidMongoCollectionName(QStringLiteral("bad$name")));
    QVERIFY(!isValidMongoCollectionName(QStringLiteral(" padded ")));

    // 2. formatMongoResultJson across all 5 formats + UTF-8 bounded truncation
    QueryResult mongoRaw;
    mongoRaw.columns = QStringList{QStringLiteral("文档")};
    mongoRaw.columnTypes = QStringList{QStringLiteral("Extended JSON")};
    mongoRaw.rows = {
        {QStringLiteral(R"({"_id":{"$oid":"507f1f77bcf86cd799439011"},"seq":9007199254740993,"created":{"$date":"2026-01-02T03:04:05Z"},"label":"中文订单","meta":{"region":"华东"},"tags":["vip","fast"]})")},
        {QStringLiteral(R"({"_id":{"$oid":"507f1f77bcf86cd799439012"},"seq":42,"extra":"第二条记录"})")},
    };

    QCOMPARE(formatMongoResultJson(QueryResult{}), QStringLiteral("[]"));

    const QString relaxedCompact = formatMongoResultJson(mongoRaw, MongoJsonFormat::RelaxedCompact);
    QVERIFY(relaxedCompact.contains(QStringLiteral(R"("$oid":"507f1f77bcf86cd799439011")")));
    QVERIFY(!relaxedCompact.contains(QLatin1Char('\n')));

    const QString canonical = formatMongoResultJson(mongoRaw, MongoJsonFormat::CanonicalIndented);
    QVERIFY(canonical.contains(QStringLiteral("$numberLong")));
    QVERIFY(canonical.contains(QStringLiteral("$numberInt")));

    const QString shellStyle = formatMongoResultJson(mongoRaw, MongoJsonFormat::ShellStyle);
    QVERIFY(shellStyle.contains(QStringLiteral("ObjectId(\"507f1f77bcf86cd799439011\")")));
    QVERIFY(shellStyle.contains(QStringLiteral("ISODate(\"2026-01-02T03:04:05Z\")")));

    const QString ndjson = formatMongoResultJson(mongoRaw, MongoJsonFormat::Ndjson);
    QCOMPARE(ndjson.split(QLatin1Char('\n')).size(), 2);

    QueryResult bigUtf8Mongo;
    bigUtf8Mongo.columns = QStringList{QStringLiteral("文档")};
    bigUtf8Mongo.columnTypes = QStringList{QStringLiteral("Extended JSON")};
    bigUtf8Mongo.rows = {{QStringLiteral(R"({"_id":"1","text":"%1"})").arg(QString(200, QChar(0x4E2D)))}};
    bool jsonTruncated = false;
    const QString clipped = formatMongoResultJson(bigUtf8Mongo, MongoJsonFormat::RelaxedCompact, 256, &jsonTruncated);
    QVERIFY(jsonTruncated);
    QVERIFY(!clipped.contains(QChar(0xFFFD)));

    // 3. flattenMongoResultTable preserves _id first, flattens heterogeneous fields, and respects column cap
    const QueryResult flat = flattenMongoResultTable(mongoRaw);
    QCOMPARE(flat.columns.first(), QStringLiteral("_id"));
    QVERIFY(flat.columns.contains(QStringLiteral("seq")));
    QVERIFY(flat.columns.contains(QStringLiteral("extra")));
    QCOMPARE(flat.rows.size(), 2);
    QVERIFY(flat.rows.at(0).at(flat.columns.indexOf(QStringLiteral("extra"))).isNull());
    QVERIFY(flat.rows.at(0).at(flat.columns.indexOf(QStringLiteral("meta"))).toString().contains(QStringLiteral("华东")));

    const QueryResult cappedCols = flattenMongoResultTable(mongoRaw, /*maxColumns=*/3);
    QCOMPARE(cappedCols.columns.size(), 3);

    // 4. URI, auth option, SSH tunnel rewrite, IAM & cell edit validation
    const auto parsedUri = parseMongoConnectionUri(
        QStringLiteral("mongodb+srv://alice:ephemeral@cluster0.example.com/analytics?authSource=admin&replicaSet=atlas-1"));
    QVERIFY(parsedUri.error.isEmpty());
    QVERIFY(parsedUri.srv);
    QVERIFY(parsedUri.tls);
    QVERIFY(parsedUri.hadEmbeddedPassword);
    QCOMPARE(parsedUri.username, QStringLiteral("alice"));
    QCOMPARE(parsedUri.database, QStringLiteral("analytics"));
    QCOMPARE(parsedUri.authSource, QStringLiteral("admin"));
    QCOMPARE(parsedUri.replicaSet, QStringLiteral("atlas-1"));

    const auto badUri = parseMongoConnectionUri(QStringLiteral("postgres://localhost/db"));
    QVERIFY(!badUri.error.isEmpty());

    const auto detailed = parseDetailedMongoConnectionUri(
        QStringLiteral("mongodb://h1:27017,h2:27017/orders?replicaSet=rs0&authSource=admin&tls=true"));
    QVERIFY(detailed.valid);
    QCOMPARE(detailed.hosts.size(), 2);
    QCOMPARE(detailed.database, QStringLiteral("orders"));
    QVERIFY(detailed.tls);

    MongoFormAuthOptions authOpts;
    authOpts.authSource = QStringLiteral("admin");
    authOpts.authMechanism = QStringLiteral("SCRAM-SHA-256");
    authOpts.replicaSet = QStringLiteral("rs0");
    authOpts.directConnection = true;
    authOpts.tls = true;
    const QString qs = buildMongoAuthQueryString(authOpts);
    QVERIFY(qs.contains(QStringLiteral("authSource=admin")));
    QVERIFY(qs.contains(QStringLiteral("authMechanism=SCRAM-SHA-256")));
    QVERIFY(qs.contains(QStringLiteral("directConnection=true")));
    QVERIFY(qs.contains(QStringLiteral("tls=true")));

    MongoFormAuthOptions badMechOpts;
    badMechOpts.authMechanism = QStringLiteral("UNSUPPORTED-MECH");
    QVERIFY(!buildMongoAuthQueryString(badMechOpts).contains(QStringLiteral("authMechanism")));

    const auto tunnel = rewriteMongoUriForSshTunnel(
        QStringLiteral("mongodb+srv://alice:ephemeral@rs.internal/app?replicaSet=rs0&tls=true"),
        QStringLiteral("127.0.0.1"), 37017, true);
    QVERIFY(tunnel.valid);
    QVERIFY(tunnel.forcedDirectConnection);
    QVERIFY(tunnel.rewrittenUri.startsWith(QStringLiteral("mongodb://alice@127.0.0.1:37017/app")));
    QVERIFY(!tunnel.rewrittenUri.contains(QStringLiteral("ephemeral")));
    QVERIFY(!tunnel.rewrittenUri.contains(QStringLiteral("replicaSet=")));
    QVERIFY(tunnel.rewrittenUri.contains(QStringLiteral("directConnection=true")));

    DocumentDbIamOptions iamBad;
    iamBad.tlsEnabled = false;
    QVERIFY(!buildDocumentDbIamQuery(iamBad).valid);

    DocumentDbIamOptions iamTraversal;
    iamTraversal.tlsEnabled = true;
    iamTraversal.tlsCaFile = QStringLiteral("/etc/../ca.pem");
    QVERIFY(!buildDocumentDbIamQuery(iamTraversal).valid);

    DocumentDbIamOptions iamGood;
    iamGood.tlsEnabled = true;
    iamGood.retryWrites = false;
    const auto iamOk = buildDocumentDbIamQuery(iamGood);
    QVERIFY(iamOk.valid);
    QVERIFY(iamOk.queryString.contains(QStringLiteral("authMechanism=MONGODB-AWS")));
    QVERIFY(iamOk.queryString.contains(QStringLiteral("authSource=%24external")));

    const auto badOid = parseMongoEditedCellValue(QStringLiteral(R"({"$oid":"not-hex"})"), true);
    QVERIFY(!badOid.valid);
    const auto goodOid = parseMongoEditedCellValue(QStringLiteral(R"({"$oid":"507f1f77bcf86cd799439011"})"), true);
    QVERIFY(goodOid.valid);
    QVERIFY(goodOid.isStructuredJson);

    const auto shellInfo = analyzeMongoShellStatement(QStringLiteral("db.getCollection('orders').count({})"), 3, 6);
    QVERIFY(shellInfo.recognized);
    QVERIFY(shellInfo.usesLegacyCount);
    QCOMPARE(shellInfo.normalizedCommand, QStringLiteral("count"));
    QCOMPARE(chooseMongoCollectionCountStrategy(QStringLiteral("{}"), 250000, false),
             QStringLiteral("estimatedDocumentCount"));
    QVERIFY(!mongoCompatibilityProfileForVersion(3, 6).supportsTransactions);
    QVERIFY(mongoCompatibilityProfileForVersion(7, 0).supportsTransactions);
}

void PriorityDatasourcesRegressionTest::livePostgreSqlBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_PG", DatabaseKind::PostgreSQL, 5432, QStringLiteral("postgres"));
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_PG_PORT (and credentials) to run live PostgreSQL boundaries.");
    const QString tbl = QStringLiteral("quesail_p5_pg_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    verifyLiveRelationalBoundaries(
        *prof,
        QStringLiteral("CREATE TABLE %1(id INT PRIMARY KEY, big_v BIGINT, txt TEXT, raw BYTEA)").arg(tbl),
        QStringLiteral("INSERT INTO %1 SELECT g, 9007199254740993 + g, repeat('x', 512) || '_中文', E'\\\\xDEADBEEF'::bytea FROM generate_series(1, 20) g").arg(tbl),
        QStringLiteral("SELECT id FROM %1 ORDER BY id").arg(tbl),
        QStringLiteral("SELECT txt, raw FROM %1 ORDER BY id LIMIT 1").arg(tbl),
        QStringLiteral("SELECT big_v, txt, NULL::text AS empty_null FROM %1 ORDER BY id LIMIT 1").arg(tbl),
        QStringLiteral("SELECT pg_sleep(5)"),
        QStringLiteral("DROP TABLE IF EXISTS %1").arg(tbl));

    // Mid-codepoint UTF-8 cell truncation preserves valid UTF-8 without U+FFFD
    auto db = connectDatabase(*prof);
    QueryLimits utf8Cap;
    utf8Cap.maxRows = 5;
    utf8Cap.maxCellBytes = 64;
    const auto utf8Res = db->execute(QStringLiteral("SELECT repeat('中', 40) AS u"), utf8Cap, cancellation());
    QVERIFY2(utf8Res.error.isEmpty(), qPrintable(utf8Res.error));
    QVERIFY(utf8Res.cellTruncated);
    const QString utf8Text = utf8Res.rows.first().first().toString();
    QVERIFY(utf8Text.contains(QStringLiteral("[已截断]")));
    QVERIFY(!utf8Text.contains(QChar(0xFFFD)));
}

void PriorityDatasourcesRegressionTest::liveMySqlBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_MYSQL", DatabaseKind::MySQL, 3306, QStringLiteral("root"));
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_MYSQL_PORT (and credentials) to run live MySQL boundaries.");
    const QString tbl = QStringLiteral("quesail_p5_my_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    verifyLiveRelationalBoundaries(
        *prof,
        QStringLiteral("CREATE TABLE %1(id INT PRIMARY KEY, big_v BIGINT, txt MEDIUMTEXT, raw MEDIUMBLOB)").arg(tbl),
        QStringLiteral("INSERT INTO %1 VALUES (1, 9007199254740993, CONCAT(REPEAT('x', 512), '_中文'), UNHEX('DEADBEEF')),"
                       "(2, 2, 'b', UNHEX('00FF')),(3, 3, 'c', UNHEX('00FF')),(4, 4, 'd', UNHEX('00FF')),"
                       "(5, 5, 'e', UNHEX('00FF')),(6, 6, 'f', UNHEX('00FF'))").arg(tbl),
        QStringLiteral("SELECT id FROM %1 ORDER BY id").arg(tbl),
        QStringLiteral("SELECT txt, raw FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("SELECT big_v, txt, NULL AS n FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("SELECT SLEEP(5)"),
        QStringLiteral("DROP TABLE IF EXISTS %1").arg(tbl));

    // Mid-codepoint UTF-8 cell truncation preserves valid UTF-8 without U+FFFD
    auto db = connectDatabase(*prof);
    QVERIFY(!db->serverVersion().isEmpty());
    QueryLimits utf8Cap;
    utf8Cap.maxRows = 5;
    utf8Cap.maxCellBytes = 64;
    const auto utf8Res = db->execute(QStringLiteral("SELECT REPEAT('中', 40) AS u"), utf8Cap, cancellation());
    QVERIFY2(utf8Res.error.isEmpty(), qPrintable(utf8Res.error));
    QVERIFY(utf8Res.cellTruncated);
    const QString utf8Text = utf8Res.rows.first().first().toString();
    QVERIFY(utf8Text.contains(QStringLiteral("[已截断]")));
    QVERIFY(!utf8Text.contains(QChar(0xFFFD)));

    // Verify catalog metadata discovery on live MySQL instance
    CatalogNode root;
    root.kind = QStringLiteral("connection");
    const auto dbs = loadCatalog(*db, *prof, root, cancellation());
    QVERIFY2(dbs.error.isEmpty(), qPrintable(dbs.error));
    QVERIFY(!dbs.nodes.isEmpty());
}

void PriorityDatasourcesRegressionTest::liveOracleBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_ORACLE", DatabaseKind::Oracle, 1521);
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_ORACLE_PORT (and credentials) to run live Oracle boundaries.");
    const QString tbl = QStringLiteral("QUESAIL_P5_ORA_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(6).toUpper());
    verifyLiveRelationalBoundaries(
        *prof,
        QStringLiteral("CREATE TABLE %1(id NUMBER PRIMARY KEY, big_v NUMBER(20), txt CLOB, raw BLOB)").arg(tbl),
        QStringLiteral("INSERT ALL "
                       "INTO %1 VALUES (1, 9007199254740993, RPAD('x', 512, 'x') || '_中文', HEXTORAW('DEADBEEF')) "
                       "INTO %1 VALUES (2, 2, 'r2', HEXTORAW('AA')) "
                       "INTO %1 VALUES (3, 3, 'r3', HEXTORAW('AA')) "
                       "INTO %1 VALUES (4, 4, 'r4', HEXTORAW('AA')) "
                       "INTO %1 VALUES (5, 5, 'r5', HEXTORAW('AA')) "
                       "INTO %1 VALUES (6, 6, 'r6', HEXTORAW('AA')) SELECT 1 FROM DUAL").arg(tbl),
        QStringLiteral("SELECT id FROM %1 ORDER BY id").arg(tbl),
        QStringLiteral("SELECT txt FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("SELECT big_v, txt FROM %1 WHERE id = 1").arg(tbl),
        QString{},
        QStringLiteral("DROP TABLE %1").arg(tbl));
}

void PriorityDatasourcesRegressionTest::liveSqlServerBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_MSSQL", DatabaseKind::SQLServer, 1433, QStringLiteral("sa"));
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_MSSQL_PORT (and credentials) to run live SQL Server boundaries.");
    const QString tbl = QStringLiteral("quesail_live_reg_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    verifyLiveRelationalBoundaries(
        *prof,
        QStringLiteral("CREATE TABLE %1(id INT PRIMARY KEY, big_v BIGINT, txt NVARCHAR(MAX), raw VARBINARY(MAX))").arg(tbl),
        QStringLiteral("INSERT INTO %1 VALUES (1, 9007199254740993, REPLICATE(N'x', 512) + N'_中文', 0xDEADBEEF),"
                       "(2,2,N'2',0x01),(3,3,N'3',0x01),(4,4,N'4',0x01),(5,5,N'5',0x01),(6,6,N'6',0x01)").arg(tbl),
        QStringLiteral("SELECT id FROM %1 ORDER BY id").arg(tbl),
        QStringLiteral("SELECT txt, raw FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("SELECT big_v, txt, NULL AS n FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("WAITFOR DELAY '00:00:05'"),
        QStringLiteral("DROP TABLE IF EXISTS %1").arg(tbl));

    // Verify SQL Server version query, UTF-8 multi-byte truncation, and catalog metadata
    auto db = connectDatabase(*prof);
    QVERIFY(!db->serverVersion().isEmpty());
    QueryLimits utf8Cap;
    utf8Cap.maxRows = 5;
    utf8Cap.maxCellBytes = 32;
    const auto utf8Res = db->execute(QStringLiteral("SELECT REPLICATE(N'中', 30) AS u"), utf8Cap, cancellation());
    QVERIFY2(utf8Res.error.isEmpty(), qPrintable(utf8Res.error));
    QVERIFY(utf8Res.cellTruncated);
    QVERIFY(!utf8Res.rows.first().first().toString().contains(QChar(0xFFFD)));

    CatalogNode root;
    root.kind = QStringLiteral("connection");
    const auto dbs = loadCatalog(*db, *prof, root, cancellation());
    QVERIFY2(dbs.error.isEmpty(), qPrintable(dbs.error));
    QVERIFY(!dbs.nodes.isEmpty());
}

void PriorityDatasourcesRegressionTest::liveDamengBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_DAMENG", DatabaseKind::Dameng, 5236, QStringLiteral("SYSDBA"));
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_DAMENG_PORT (and credentials) to run live Dameng boundaries.");
    const QString suffix = QUuid::createUuid().toString(QUuid::Id128).left(6).toUpper();
    const QString tbl = QStringLiteral("QUESAIL_LIVE_REG_%1").arg(suffix);
    verifyLiveRelationalBoundaries(
        *prof,
        QStringLiteral("CREATE TABLE %1(id INT PRIMARY KEY, big_v BIGINT, txt CLOB, raw BLOB)").arg(tbl),
        QStringLiteral("INSERT INTO %1 SELECT level, 9007199254740993 + level, RPAD('x', 512, 'x') || '_中文', HEXTORAW('DEADBEEF') "
                       "FROM DUAL CONNECT BY level <= 8").arg(tbl),
        QStringLiteral("SELECT id FROM %1 ORDER BY id").arg(tbl),
        QStringLiteral("SELECT txt FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("SELECT big_v, txt FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("CALL DBMS_LOCK.SLEEP(5)"),
        QStringLiteral("DROP TABLE %1").arg(tbl));

    // Probe DM8 version, UTF-8 truncation, schema/catalog metadata, materialized view, and tablespaces
    auto db = connectDatabase(*prof);
    QVERIFY(db != nullptr && db->healthy());
    QVERIFY(!db->serverVersion().isEmpty());

    const QString catTbl = QStringLiteral("QUESAIL_LIVE_REG_CAT_%1").arg(suffix);
    const QString catMv = QStringLiteral("QUESAIL_LIVE_REG_MV_%1").arg(suffix);
    const auto cleanupDmObjects = qScopeGuard([&] {
        (void)db->execute(QStringLiteral("DROP MATERIALIZED VIEW %1").arg(catMv), {}, cancellation());
        (void)db->execute(QStringLiteral("DROP TABLE %1").arg(catTbl), {}, cancellation());
    });
    const auto createCat = db->execute(
        QStringLiteral("CREATE TABLE %1(id INT PRIMARY KEY, title VARCHAR(128))").arg(catTbl), {}, cancellation());
    QVERIFY2(createCat.error.isEmpty(), qPrintable(createCat.error));
    (void)db->execute(QStringLiteral("INSERT INTO %1 VALUES (1, 'DM8_中文')").arg(catTbl), {}, cancellation());

    QueryLimits utf8Cap;
    utf8Cap.maxRows = 5;
    utf8Cap.maxCellBytes = 64;
    const auto utf8Res = db->execute(QStringLiteral("SELECT RPAD('中', 80, '中') FROM DUAL"), utf8Cap, cancellation());
    QVERIFY2(utf8Res.error.isEmpty(), qPrintable(utf8Res.error));
    QVERIFY(utf8Res.cellTruncated);
    QVERIFY(!utf8Res.rows.first().first().toString().contains(QChar(0xFFFD)));

    CatalogNode root;
    root.kind = QStringLiteral("connection");
    const auto schemas = loadCatalog(*db, *prof, root, cancellation());
    QVERIFY2(schemas.error.isEmpty(), qPrintable(schemas.error));
    QVERIFY(!schemas.nodes.isEmpty());

    const QString owner = prof->user.isEmpty() ? QStringLiteral("SYSDBA") : prof->user.toUpper();
    CatalogNode schemaNode;
    schemaNode.kind = QStringLiteral("schema");
    schemaNode.schema = owner;
    schemaNode.name = owner;
    const auto folders = loadCatalog(*db, *prof, schemaNode, cancellation());
    QVERIFY2(folders.error.isEmpty(), qPrintable(folders.error));
    bool hasMvFolder = false;
    bool hasSeqFolder = false;
    for (const auto &f : folders.nodes) {
        if (f.kind == QLatin1String("materializedViews")) hasMvFolder = true;
        if (f.kind == QLatin1String("sequences")) hasSeqFolder = true;
    }
    QVERIFY(hasMvFolder);
    QVERIFY(hasSeqFolder);

    CatalogNode tablesNode = schemaNode;
    tablesNode.kind = QStringLiteral("tables");
    const auto tablesCat = loadCatalog(*db, *prof, tablesNode, cancellation());
    QVERIFY2(tablesCat.error.isEmpty(), qPrintable(tablesCat.error));
    bool foundCatTable = false;
    for (const auto &t : tablesCat.nodes) {
        if (t.object == catTbl) {
            foundCatTable = true;
            break;
        }
    }
    QVERIFY2(foundCatTable, "Newly created DM8 temporary table should appear in schema catalog.");

    CatalogNode colsNode = schemaNode;
    colsNode.kind = QStringLiteral("columns");
    colsNode.object = catTbl;
    const auto colsCat = loadCatalog(*db, *prof, colsNode, cancellation());
    QVERIFY2(colsCat.error.isEmpty(), qPrintable(colsCat.error));
    QCOMPARE(colsCat.nodes.size(), 2);

    const auto mvCreate = db->execute(
        QStringLiteral("CREATE MATERIALIZED VIEW %1 AS SELECT id, title FROM %2").arg(catMv, catTbl), {}, cancellation());
    if (mvCreate.error.isEmpty()) {
        CatalogNode mvFolder = schemaNode;
        mvFolder.kind = QStringLiteral("materializedViews");
        const auto mvs = loadCatalog(*db, *prof, mvFolder, cancellation());
        QVERIFY2(mvs.error.isEmpty(), qPrintable(mvs.error));
        bool foundMv = false;
        for (const auto &m : mvs.nodes) {
            if (m.object == catMv) {
                foundMv = true;
                break;
            }
        }
        QVERIFY2(foundMv, "DM8 materialized view should be discovered via sys.vsysobjects BITAND(info1,512).");
    }

    const auto ts = loadTablespaces(*db, *prof, cancellation());
    QVERIFY2(ts.error.isEmpty(), qPrintable(ts.error));
    QVERIFY(!ts.nodes.isEmpty());
}

void PriorityDatasourcesRegressionTest::liveKingbaseBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_KINGBASE", DatabaseKind::Kingbase, 54321, QStringLiteral("system"));
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_KINGBASE_PORT (and credentials) to run live KingbaseES boundaries.");
    const QString tbl = QStringLiteral("quesail_p5_kb_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    verifyLiveRelationalBoundaries(
        *prof,
        QStringLiteral("CREATE TABLE %1(id INT PRIMARY KEY, big_v BIGINT, txt TEXT, raw BYTEA)").arg(tbl),
        QStringLiteral("INSERT INTO %1 SELECT g, 9007199254740993 + g, repeat('x', 512) || '_中文', E'\\\\xDEADBEEF'::bytea FROM generate_series(1, 10) g").arg(tbl),
        QStringLiteral("SELECT id FROM %1 ORDER BY id").arg(tbl),
        QStringLiteral("SELECT txt, raw FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("SELECT big_v, txt FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("SELECT pg_sleep(5)"),
        QStringLiteral("DROP TABLE IF EXISTS %1").arg(tbl));
}

void PriorityDatasourcesRegressionTest::liveOceanBaseBoundaries() {
    const auto kind = qEnvironmentVariable("QUESAIL_LIVE_OCEANBASE_MODE").compare(QStringLiteral("oracle"), Qt::CaseInsensitive) == 0
                          ? DatabaseKind::OceanBaseOracle
                          : DatabaseKind::OceanBase;
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_OCEANBASE", kind, 2881);
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_OCEANBASE_PORT (and credentials) to run live OceanBase boundaries.");
    const QString tbl = QStringLiteral("quesail_p5_ob_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    verifyLiveRelationalBoundaries(
        *prof,
        QStringLiteral("CREATE TABLE %1(id INT PRIMARY KEY, big_v BIGINT, txt LONGTEXT)").arg(tbl),
        QStringLiteral("INSERT INTO %1 VALUES (1,9007199254740993,CONCAT(REPEAT('x',512),'_中文')),(2,2,'2'),(3,3,'3'),(4,4,'4'),(5,5,'5'),(6,6,'6')").arg(tbl),
        QStringLiteral("SELECT id FROM %1 ORDER BY id").arg(tbl),
        QStringLiteral("SELECT txt FROM %1 WHERE id = 1").arg(tbl),
        QStringLiteral("SELECT big_v, txt FROM %1 WHERE id = 1").arg(tbl),
        QString{},
        QStringLiteral("DROP TABLE IF EXISTS %1").arg(tbl));
}

void PriorityDatasourcesRegressionTest::liveClickHouseBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_CLICKHOUSE", DatabaseKind::ClickHouse, 9000, QStringLiteral("default"));
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_CLICKHOUSE_PORT (and credentials) to run live ClickHouse boundaries.");
    if (!availableDrivers().contains(DatabaseKind::ClickHouse))
        QSKIP("ClickHouse driver unavailable in this build.");

    auto db = connectDatabase(*prof);
    QVERIFY(db != nullptr && db->healthy());

    QueryLimits rowCap;
    rowCap.maxRows = 5;
    const auto rows = db->execute(QStringLiteral("SELECT number FROM numbers(50)"), rowCap, cancellation());
    QVERIFY2(rows.error.isEmpty(), qPrintable(rows.error));
    QCOMPARE(rows.rows.size(), 5);
    QVERIFY(rows.truncated);

    QueryLimits cellCap;
    cellCap.maxRows = 5;
    cellCap.maxCellBytes = 32;
    const auto lob = db->execute(QStringLiteral("SELECT repeat('c', 256) AS s"), cellCap, cancellation());
    QVERIFY2(lob.error.isEmpty(), qPrintable(lob.error));
    QVERIFY(lob.cellTruncated);
    QVERIFY(lob.rows.first().first().toString().toUtf8().size() <= 32);

    // Multi-byte UTF-8 boundary truncation preserves valid QString without U+FFFD
    const auto utf8Lob = db->execute(QStringLiteral("SELECT repeat('中', 40) AS u"), cellCap, cancellation());
    QVERIFY2(utf8Lob.error.isEmpty(), qPrintable(utf8Lob.error));
    QVERIFY(utf8Lob.cellTruncated);
    QCOMPARE(utf8Lob.rows.first().first().userType(), QMetaType::QString);
    const QString utf8Text = utf8Lob.rows.first().first().toString();
    QVERIFY(!utf8Text.contains(QChar(0xFFFD)));
    QVERIFY(utf8Text.toUtf8().size() <= 32);

    // 64-bit integer precision, UTF-8/emoji, and NULL
    const auto special = db->execute(
        QStringLiteral("SELECT toInt64(9007199254740993) AS big_v, '中文_🚀' AS txt, CAST(NULL AS Nullable(String)) AS n"),
        {}, cancellation());
    QVERIFY2(special.error.isEmpty(), qPrintable(special.error));
    QCOMPARE(special.rows.first().at(0).toLongLong(), 9007199254740993LL);
    QCOMPARE(special.rows.first().at(1).toString(), QString::fromUtf8("中文_🚀"));
    QVERIFY(special.rows.first().at(2).isNull());

    // Client profile readOnly=true is rejected by design in favor of server-authorized read-only accounts
    ConnectionProfile ro = *prof;
    ro.readOnly = true;
    QVERIFY_THROWS_EXCEPTION(std::runtime_error, (void)connectDatabase(ro));

    if (!prof->password.isEmpty()) {
        ConnectionProfile badAuth = *prof;
        badAuth.password = QStringLiteral("invalid_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
        QVERIFY_THROWS_EXCEPTION(std::exception, (void)connectDatabase(badAuth));
    }

    // Verify server-side readonly=1 account blocks DDL/DML when access management is enabled
    const QString roUser = QStringLiteral("quesail_ch_ro_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    const QString roPass = QStringLiteral("ChRo_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(12));
    const auto createRoUser = db->execute(
        QStringLiteral("CREATE USER IF NOT EXISTS %1 IDENTIFIED WITH sha256_password BY '%2' SETTINGS readonly = 1")
            .arg(roUser, roPass),
        {}, cancellation());
    if (createRoUser.error.isEmpty()) {
        const auto dropRoUser = qScopeGuard([&] {
            (void)db->execute(QStringLiteral("DROP USER IF EXISTS %1").arg(roUser), {}, cancellation());
        });
        ConnectionProfile serverRo = *prof;
        serverRo.user = roUser;
        serverRo.password = roPass;
        serverRo.credentialSource = CredentialSource::Prompt;
        auto roUserDb = connectDatabase(serverRo);
        QVERIFY(roUserDb != nullptr && roUserDb->healthy());
        const auto roSelect = roUserDb->execute(QStringLiteral("SELECT 1"), {}, cancellation());
        QVERIFY2(roSelect.error.isEmpty(), qPrintable(roSelect.error));
        const auto roDdl = roUserDb->execute(
            QStringLiteral("CREATE TABLE IF NOT EXISTS quesail_ro_ch(id UInt32) ENGINE=Memory"),
            {}, cancellation());
        QVERIFY(!roDdl.error.isEmpty());
    }
}

void PriorityDatasourcesRegressionTest::liveRedisBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_REDIS", DatabaseKind::Redis, 6379);
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_REDIS_PORT (and credentials) to run live Redis boundaries.");
    if (!availableDrivers().contains(DatabaseKind::Redis))
        QSKIP("Redis driver unavailable in this build.");

    auto db = connectDatabase(*prof);
    QVERIFY(db != nullptr && db->healthy());
    QVERIFY(!db->serverVersion().isEmpty());

    const QString suffix = QUuid::createUuid().toString(QUuid::Id128).left(8);
    const QString key = QStringLiteral("quesail:live_reg:%1").arg(suffix);
    const QString utf8Key = QStringLiteral("quesail:live_reg:utf8:%1").arg(suffix);
    const QString hashKey = QStringLiteral("quesail:live_reg:hash:%1").arg(suffix);
    const auto cleanupKeys = qScopeGuard([&] {
        (void)db->execute(QStringLiteral("DEL %1 %2 %3").arg(key, utf8Key, hashKey), {}, cancellation());
    });
    QVERIFY(db->execute(QStringLiteral("SET %1 \"%2\"").arg(key, QString(256, QLatin1Char('r'))), {}, cancellation()).error.isEmpty());
    QVERIFY(db->execute(QStringLiteral("SET %1 \"%2\"").arg(utf8Key, QString(40, QChar(0x4E2D))), {}, cancellation()).error.isEmpty());
    QVERIFY(db->execute(QStringLiteral("HSET %1 f1 \"中文值\"").arg(hashKey), {}, cancellation()).error.isEmpty());

    QueryLimits cellCap;
    cellCap.maxCellBytes = 32;
    const auto got = db->execute(QStringLiteral("GET %1").arg(key), cellCap, cancellation());
    QVERIFY2(got.error.isEmpty(), qPrintable(got.error));
    QVERIFY(got.cellTruncated);

    const auto gotUtf8 = db->execute(QStringLiteral("GET %1").arg(utf8Key), cellCap, cancellation());
    QVERIFY2(gotUtf8.error.isEmpty(), qPrintable(gotUtf8.error));
    QVERIFY(gotUtf8.cellTruncated);
    QCOMPARE(gotUtf8.rows.first().at(1).userType(), QMetaType::QString);
    const QString utf8Val = gotUtf8.rows.first().at(1).toString();
    QVERIFY(!utf8Val.contains(QChar(0xFFFD)));
    QVERIFY(utf8Val.toUtf8().size() <= 32);

    const auto hget = db->execute(QStringLiteral("HGET %1 f1").arg(hashKey), {}, cancellation());
    QVERIFY2(hget.error.isEmpty(), qPrintable(hget.error));
    QCOMPARE(hget.rows.first().at(1).toString(), QStringLiteral("中文值"));

    const auto scan = db->execute(QStringLiteral("SCAN 0 MATCH quesail:live_reg:* COUNT 50"), {}, cancellation());
    QVERIFY2(scan.error.isEmpty(), qPrintable(scan.error));

    ConnectionProfile ro = *prof;
    ro.readOnly = true;
    auto roDb = connectDatabase(ro);
    QVERIFY(!roDb->execute(QStringLiteral("DEL %1").arg(key), {}, cancellation()).error.isEmpty());

    if (!prof->password.isEmpty()) {
        ConnectionProfile badAuth = *prof;
        badAuth.password = QStringLiteral("invalid_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
        QVERIFY_THROWS_EXCEPTION(std::exception, (void)connectDatabase(badAuth));
    }
}

void PriorityDatasourcesRegressionTest::liveElasticsearchBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_ES", DatabaseKind::Elasticsearch, 9200);
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_ES_PORT (and credentials) to run live Elasticsearch boundaries.");
    auto db = connectDatabase(*prof);
    QVERIFY(db != nullptr && db->healthy());

    const auto info = db->execute(QStringLiteral(R"({"operation":"info"})"), {}, cancellation());
    QVERIFY2(info.error.isEmpty(), qPrintable(info.error));

    const QString runId = QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
    const QString idx = QStringLiteral("quesail_live_reg_%1").arg(runId);
    const QString idxV2 = QStringLiteral("quesail_live_reg_%1_v2").arg(runId);
    const auto createWithSettings = [&](const QString &name) {
        return db->execute(
            QStringLiteral(R"({"operation":"createIndex","index":"%1","body":{"settings":{"number_of_shards":1,"number_of_replicas":0},"mappings":{"properties":{"title":{"type":"text"},"status":{"type":"keyword"},"amount":{"type":"long"}}}}})").arg(name),
            {}, cancellation());
    };
    const auto c1 = createWithSettings(idx);
    QVERIFY2(c1.error.isEmpty(), qPrintable(c1.error));
    const auto c2 = createWithSettings(idxV2);
    QVERIFY2(c2.error.isEmpty(), qPrintable(c2.error));

    QString createdUuid;
    QString createdV2Uuid;
    const auto indices = db->execute(QStringLiteral(R"({"operation":"indices"})"), {}, cancellation());
    QVERIFY2(indices.error.isEmpty(), qPrintable(indices.error));
    for (const auto &row : indices.rows) {
        if (row.size() < 2) continue;
        const QString name = row.first().toString();
        const auto doc = QJsonDocument::fromJson(row.at(1).toString().toUtf8()).object();
        if (name == idx)
            createdUuid = doc.value(QStringLiteral("uuid")).toString();
        else if (name == idxV2)
            createdV2Uuid = doc.value(QStringLiteral("uuid")).toString();
    }
    const auto cleanupIndex = qScopeGuard([&] {
        if (!createdUuid.isEmpty()) {
            (void)db->execute(
                QStringLiteral(R"({"operation":"deleteIndex","index":"%1","uuid":"%2","confirm":"%1"})").arg(idx, createdUuid),
                {}, cancellation());
        }
        if (!createdV2Uuid.isEmpty()) {
            (void)db->execute(
                QStringLiteral(R"({"operation":"deleteIndex","index":"%1","uuid":"%2","confirm":"%1"})").arg(idxV2, createdV2Uuid),
                {}, cancellation());
        }
    });
    QVERIFY(!createdUuid.isEmpty());
    QVERIFY(!createdV2Uuid.isEmpty());

    QueryLimits cap;
    cap.maxRows = 3;
    cap.maxCellBytes = 64;
    const auto mapping = db->execute(
        QStringLiteral(R"({"operation":"mapping","index":"%1"})").arg(idx), {}, cancellation());
    QVERIFY2(mapping.error.isEmpty(), qPrintable(mapping.error));
    QCOMPARE(mapping.rows.size(), 1);
    const QJsonObject mappingDoc = QJsonDocument::fromJson(mapping.rows.first().at(1).toString().toUtf8()).object();
    const auto inferredFields = inferElasticsearchFieldsFromMapping(mappingDoc, idx);
    QVERIFY(inferredFields.size() >= 3);

    // Verify ES Bulk data generation + direct write against live ES
    DocumentGenerationSpec genSpec;
    genSpec.targetKind = DataGenerationTargetKind::Elasticsearch;
    genSpec.targetObject = idx;
    genSpec.count = 6;
    genSpec.batchSize = 4;
    genSpec.seed = 42;
    genSpec.idStrategy = DocumentIdStrategy::SequentialPrefix;
    genSpec.idPrefix = QStringLiteral("gen_");
    genSpec.esRefreshPolicy = QStringLiteral("wait_for");
    genSpec.outputMode = DocumentOutputMode::DirectWrite;
    genSpec.fields = inferredFields;

    const auto sampleBatch = generateDocumentBatch(genSpec, 0, 2);
    QCOMPARE(sampleBatch.size(), 2);
    const QString generatedNdjson = formatElasticsearchBulkNdjson(idx, sampleBatch, genSpec, 0);
    QVERIFY(generatedNdjson.contains(QStringLiteral("\"_id\":\"gen_1\"")));

    const auto genResult = executeDocumentDataGeneration(*prof, genSpec, cancellation());
    QVERIFY2(genResult.error.isEmpty(), qPrintable(genResult.error));
    QVERIFY(genResult.applied);
    QCOMPARE(genResult.writtenCount, qint64(6));

    const auto searched = db->execute(
        QStringLiteral(R"({"operation":"search","index":"%1","body":{"size":5,"query":{"match_all":{}}}})").arg(idx),
        cap, cancellation());
    QVERIFY2(searched.error.isEmpty(), qPrintable(searched.error));
    QCOMPARE(searched.rows.size(), 3);
    QVERIFY(searched.truncated);

    // Cluster telemetry, document CRUD, bulk, alias creation & switch, templates, refresh, close/open, and REST
    const auto health = db->execute(QStringLiteral(R"({"operation":"clusterHealth"})"), {}, cancellation());
    QVERIFY2(health.error.isEmpty(), qPrintable(health.error));
    QVERIFY(!health.rows.isEmpty());

    const auto nodes = db->execute(QStringLiteral(R"({"operation":"nodes"})"), {}, cancellation());
    QVERIFY2(nodes.error.isEmpty(), qPrintable(nodes.error));
    QVERIFY(!nodes.rows.isEmpty());

    const auto shards = db->execute(
        QStringLiteral(R"({"operation":"shards","index":"%1"})").arg(idx), {}, cancellation());
    QVERIFY2(shards.error.isEmpty(), qPrintable(shards.error));
    QVERIFY(!shards.rows.isEmpty());

    const auto putDoc = db->execute(
        QStringLiteral(R"({"operation":"indexDocument","index":"%1","id":"d1","body":{"title":"Live Doc 中文","status":"active","amount":100}})").arg(idx),
        {}, cancellation());
    QVERIFY2(putDoc.error.isEmpty(), qPrintable(putDoc.error));
    QCOMPARE(putDoc.rows.first().at(3).toString(), QStringLiteral("created"));

    const auto getDoc = db->execute(
        QStringLiteral(R"({"operation":"getDocument","index":"%1","id":"d1"})").arg(idx),
        {}, cancellation());
    QVERIFY2(getDoc.error.isEmpty(), qPrintable(getDoc.error));
    QCOMPARE(getDoc.rows.first().at(3).toString(), QStringLiteral("true"));

    const auto updDoc = db->execute(
        QStringLiteral(R"({"operation":"updateDocument","index":"%1","id":"d1","body":{"doc":{"status":"updated"}}})").arg(idx),
        {}, cancellation());
    QVERIFY2(updDoc.error.isEmpty(), qPrintable(updDoc.error));
    QCOMPARE(updDoc.rows.first().at(3).toString(), QStringLiteral("updated"));

    const auto bulkRes = db->execute(
        QStringLiteral(R"({"operation":"bulk","index":"%1","actions":[{"action":"index","id":"b1","doc":{"title":"Bulk 1","status":"ok","amount":1}},{"action":"index","id":"b2","doc":{"title":"Bulk 2","status":"ok","amount":2}}]})").arg(idx),
        {}, cancellation());
    QVERIFY2(bulkRes.error.isEmpty(), qPrintable(bulkRes.error));
    QCOMPARE(bulkRes.rows.first().at(2).toInt(), 2);
    QCOMPARE(bulkRes.rows.first().at(3).toInt(), 0);

    // Alias creation -> verification -> atomic alias switch to idxV2 -> verification -> cleanup
    const auto aliasName = idx + QStringLiteral("_alias");
    const auto addAlias = db->execute(
        QStringLiteral(R"({"operation":"updateAliases","body":{"actions":[{"add":{"index":"%1","alias":"%2"}}]}})").arg(idx, aliasName),
        {}, cancellation());
    QVERIFY2(addAlias.error.isEmpty(), qPrintable(addAlias.error));

    const auto switchAlias = db->execute(
        QStringLiteral(R"({"operation":"updateAliases","body":{"actions":[{"remove":{"index":"%1","alias":"%3"}},{"add":{"index":"%2","alias":"%3"}}]}})").arg(idx, idxV2, aliasName),
        {}, cancellation());
    QVERIFY2(switchAlias.error.isEmpty(), qPrintable(switchAlias.error));

    const auto aliasList = db->execute(QStringLiteral(R"({"operation":"aliases"})"), {}, cancellation());
    QVERIFY2(aliasList.error.isEmpty(), qPrintable(aliasList.error));
    bool aliasPointedToV2 = false;
    for (const auto &row : aliasList.rows) {
        if (row.size() >= 2 && row.first().toString() == aliasName) {
            const auto obj = QJsonDocument::fromJson(row.at(1).toString().toUtf8()).object();
            if (obj.value(QStringLiteral("index")).toString() == idxV2)
                aliasPointedToV2 = true;
        }
    }
    QVERIFY2(aliasPointedToV2, "Atomic alias switch should point alias to secondary temp index.");

    const auto delAlias = db->execute(
        QStringLiteral(R"({"operation":"updateAliases","body":{"actions":[{"remove":{"index":"%1","alias":"%2"}}]}})").arg(idxV2, aliasName),
        {}, cancellation());
    QVERIFY2(delAlias.error.isEmpty(), qPrintable(delAlias.error));

    const auto tmplName = idx + QStringLiteral("_tmpl");
    const auto putTmpl = db->execute(
        QStringLiteral(R"({"operation":"putIndexTemplate","name":"%1","body":{"index_patterns":["%2-*"],"priority":150,"template":{"settings":{"number_of_shards":1,"number_of_replicas":0}}}})").arg(tmplName, idx),
        {}, cancellation());
    QVERIFY2(putTmpl.error.isEmpty(), qPrintable(putTmpl.error));
    const auto cleanupTmpl = qScopeGuard([&] {
        (void)db->execute(
            QStringLiteral(R"({"operation":"deleteIndexTemplate","name":"%1","confirm":"%1"})").arg(tmplName),
            {}, cancellation());
    });
    const auto tmpls = db->execute(QStringLiteral(R"({"operation":"indexTemplates"})"), {}, cancellation());
    QVERIFY2(tmpls.error.isEmpty(), qPrintable(tmpls.error));

    const auto closed = db->execute(QStringLiteral(R"({"operation":"closeIndex","index":"%1"})").arg(idx), {}, cancellation());
    QVERIFY2(closed.error.isEmpty(), qPrintable(closed.error));
    const auto opened = db->execute(QStringLiteral(R"({"operation":"openIndex","index":"%1"})").arg(idx), {}, cancellation());
    QVERIFY2(opened.error.isEmpty(), qPrintable(opened.error));

    const auto delDoc = db->execute(
        QStringLiteral(R"({"operation":"deleteDocument","index":"%1","id":"d1"})").arg(idx), {}, cancellation());
    QVERIFY2(delDoc.error.isEmpty(), qPrintable(delDoc.error));

    const auto restSearch = db->execute(
        QStringLiteral(R"({"operation":"rest","method":"POST","path":"/%1/_search","body":{"size":2,"query":{"match_all":{}}}})").arg(idx),
        {}, cancellation());
    QVERIFY2(restSearch.error.isEmpty(), qPrintable(restSearch.error));
    QCOMPARE(restSearch.rows.first().at(0).toInt(), 200);
    QVERIFY(restSearch.rows.first().at(2).toString().contains(QStringLiteral("hits")));

    const auto restCat = db->execute(
        QStringLiteral(R"({"operation":"rest","method":"GET","path":"/_cat/indices/%1?format=json"})").arg(idx),
        {}, cancellation());
    QVERIFY2(restCat.error.isEmpty(), qPrintable(restCat.error));
    QCOMPARE(restCat.rows.first().at(0).toInt(), 200);
    QVERIFY(restCat.rows.first().at(2).toString().contains(idx));

    ConnectionProfile ro = *prof;
    ro.readOnly = true;
    auto roDb = connectDatabase(ro);
    QVERIFY(!roDb->execute(QStringLiteral(R"({"operation":"createIndex","index":"quesail-ro-fail","body":{}})"), {}, cancellation()).error.isEmpty());

    if (!prof->password.isEmpty()) {
        ConnectionProfile badAuth = *prof;
        badAuth.password = QStringLiteral("invalid_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
        QVERIFY_THROWS_EXCEPTION(std::exception, (void)connectDatabase(badAuth));
    }
}

void PriorityDatasourcesRegressionTest::liveKafkaBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_KAFKA", DatabaseKind::Kafka, 9092);
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_KAFKA_PORT to run live Kafka boundaries.");
    if (!availableDrivers().contains(DatabaseKind::Kafka))
        QSKIP("Kafka driver unavailable in this build.");

    auto db = connectDatabase(*prof);
    QVERIFY(db != nullptr && db->healthy());
    const auto topics = db->tables();
    QVERIFY(!db->serverVersion().isEmpty());
    if (!topics.isEmpty()) {
        QueryLimits cap;
        cap.maxRows = 5;
        const auto preview = db->execute(
            QStringLiteral(R"({"operation":"preview","topic":"%1","partition":0,"offset":"0"})").arg(topics.first()),
            cap, cancellation());
        QVERIFY(preview.error.isEmpty() || !preview.cancelled);
    }
}

void PriorityDatasourcesRegressionTest::liveMongoDbBoundaries() {
    const auto prof = loadLiveProfileFromEnv("QUESAIL_LIVE_MONGO", DatabaseKind::MongoDb, 27017);
    if (!prof)
        QSKIP("Set QUESAIL_LIVE_MONGO_PORT (and credentials) to run live MongoDB boundaries.");
    if (!availableDrivers().contains(DatabaseKind::MongoDb))
        QSKIP("MongoDB driver is not compiled/enabled in this build.");

    ConnectionProfile effective = *prof;
    if (effective.database.isEmpty())
        effective.database = QStringLiteral("admin");

    auto db = connectDatabase(effective);
    QVERIFY(db != nullptr && db->healthy());
    QVERIFY(!db->serverVersion().isEmpty());

    const auto ping = db->execute(QStringLiteral(R"({"ping":1})"), {}, cancellation());
    QVERIFY2(ping.error.isEmpty(), qPrintable(ping.error));

    const auto dbs = db->execute(QStringLiteral(R"({"listDatabases":1,"nameOnly":true})"), {}, cancellation());
    QVERIFY2(dbs.error.isEmpty(), qPrintable(dbs.error));
    QVERIFY(!dbs.rows.isEmpty());

    const QString coll = QStringLiteral("quesail_live_reg_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8).toLower());
    const auto cleanupColl = qScopeGuard([&] {
        (void)db->execute(QStringLiteral(R"({"drop":"%1"})").arg(coll), {}, cancellation());
    });

    const QString bigStr(512, QLatin1Char('m'));
    const auto inserted = db->execute(
        QStringLiteral(R"({"insert":"%1","documents":[{"seq":1,"big":9007199254740993,"txt":"%2_中文"},{"seq":2,"txt":"row2"},{"seq":3,"txt":"row3"},{"seq":4,"txt":"row4"}]})").arg(coll, bigStr),
        {}, cancellation());
    QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));

    QueryLimits cap;
    cap.maxRows = 2;
    cap.maxCellBytes = 64;
    const auto found = db->execute(
        QStringLiteral(R"({"find":"%1","sort":{"seq":1}})").arg(coll),
        cap, cancellation());
    QVERIFY2(found.error.isEmpty(), qPrintable(found.error));
    QCOMPARE(found.rows.size(), 2);
    QVERIFY(found.truncated);
    QVERIFY(found.cellTruncated);

    if (!effective.password.isEmpty()) {
        ConnectionProfile badAuth = effective;
        badAuth.password = QStringLiteral("invalid_") + QUuid::createUuid().toString(QUuid::Id128).left(8);
        QVERIFY_THROWS_EXCEPTION(std::exception, (void)connectDatabase(badAuth));
    }
}

QTEST_GUILESS_MAIN(PriorityDatasourcesRegressionTest)
#include "priority_datasources_regression_test.moc"
