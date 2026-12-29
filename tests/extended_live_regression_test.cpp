// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/mq_payload_codec.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ssh_tunnel.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopeGuard>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <memory>
#include <optional>

using namespace quesail;

namespace {

std::optional<int> parseEnvPort(const char* envName) {
    const QString raw = qEnvironmentVariable(envName).trimmed();
    if (raw.isEmpty())
        return std::nullopt;
    bool ok = false;
    const int port = raw.toInt(&ok);
    if (!ok || port <= 0 || port > 65535)
        return std::nullopt;
    return port;
}

std::optional<ConnectionProfile> loadLiveProfile(const char* prefix,
                                                 DatabaseKind kind,
                                                 const QString& defaultUser,
                                                 const QString& defaultDb) {
    const QByteArray portKey = QByteArray(prefix) + "_PORT";
    const std::optional<int> portOpt = parseEnvPort(portKey.constData());
    if (!portOpt.has_value())
        return std::nullopt;

    ConnectionProfile p;
    p.id = QStringLiteral("ext-live-%1").arg(QString::fromLatin1(prefix).toLower());
    p.name = QStringLiteral("Extended Live %1").arg(QString::fromLatin1(prefix));
    p.driver = kind;
    p.host = qEnvironmentVariable((QByteArray(prefix) + "_HOST").constData(), QStringLiteral("127.0.0.1")).trimmed();
    p.port = *portOpt;
    p.user = qEnvironmentVariable((QByteArray(prefix) + "_USER").constData(), defaultUser);
    p.password = qEnvironmentVariable((QByteArray(prefix) + "_PASSWORD").constData());
    p.database = qEnvironmentVariable((QByteArray(prefix) + "_DB").constData(), defaultDb);
    p.jdbcDriverJar = qEnvironmentVariable((QByteArray(prefix) + "_JAR").constData());
    p.tls = qEnvironmentVariableIntValue((QByteArray(prefix) + "_TLS").constData()) == 1;
    p.credentialSource = p.password.isEmpty()
        ? CredentialSource::Passwordless
        : CredentialSource::Prompt;
    p.advanced.connectTimeout = 8;
    p.advanced.readTimeout = 25;
    p.advanced.writeTimeout = 20;
    return p;
}

QString uniqueTempTableName(const char* tag) {
    const QString suffix = QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
    return QStringLiteral("q_ext_%1_%2").arg(QString::fromLatin1(tag), suffix);
}

QueryLimits boundedLimits() {
    QueryLimits lim;
    lim.maxRows = 200;
    lim.maxBytes = 2 * 1024 * 1024;
    lim.maxCellBytes = 65536;
    return lim;
}

void execBestEffort(Database& db, const QString& sql, const Cancellation& cancel) {
    try {
        (void)db.execute(sql, boundedLimits(), cancel);
    } catch (const std::exception&) {
    }
}

bool containsTextCaseInsensitive(const QueryResult& res, const QString& needle) {
    const QString lowerNeedle = needle.toLower();
    for (int r = 0; r < int(res.rows.size()); ++r) {
        const auto& row = res.rows.at(r);
        for (int c = 0; c < int(row.size()); ++c) {
            if (row.at(c).toString().toLower().contains(lowerNeedle))
                return true;
        }
    }
    return false;
}

} // namespace

class ExtendedLiveRegressionTest : public QObject {
    Q_OBJECT

private slots:
    void localSqliteTempDbSanity() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = QDir(dir.path()).filePath(QStringLiteral("extended-sanity.db"));
        {
            QFile seed(dbPath);
            QVERIFY(seed.open(QIODevice::WriteOnly | QIODevice::Truncate));
        }

        ConnectionProfile p;
        p.id = QStringLiteral("ext-live-sqlite");
        p.name = QStringLiteral("Extended Local SQLite");
        p.driver = DatabaseKind::SQLite;
        p.database = dbPath;
        p.credentialSource = CredentialSource::Passwordless;

        std::unique_ptr<Database> db = connectDatabase(p);
        QVERIFY(db != nullptr && db->healthy());

        const auto cancel = cancellation();
        const QueryLimits lim = boundedLimits();
        const QString table = uniqueTempTableName("sqlite");
        const QString qTable = quoteIdentifier(table, DatabaseKind::SQLite);

        const auto dropGuard = qScopeGuard([&]() {
            execBestEffort(*db, QStringLiteral("DROP TABLE IF EXISTS %1").arg(qTable), cancel);
        });

        const QueryResult created = db->execute(
            QStringLiteral("CREATE TABLE %1 (id INTEGER PRIMARY KEY, label TEXT NOT NULL)").arg(qTable),
            lim, cancel);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));

        const QueryResult inserted = db->execute(
            QStringLiteral("INSERT INTO %1 (id, label) VALUES (1, 'alpha'), (2, 'beta')").arg(qTable),
            lim, cancel);
        QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));

        const QueryResult altered = db->execute(
            QStringLiteral("ALTER TABLE %1 ADD COLUMN note TEXT DEFAULT 'ok'").arg(qTable),
            lim, cancel);
        QVERIFY2(altered.error.isEmpty(), qPrintable(altered.error));

        const QueryResult selected = db->execute(
            QStringLiteral("SELECT id, label, note FROM %1 ORDER BY id").arg(qTable),
            lim, cancel);
        QVERIFY2(selected.error.isEmpty(), qPrintable(selected.error));
        QCOMPARE(int(selected.rows.size()), 2);
        QCOMPARE(selected.rows.at(0).at(2).toString(), QStringLiteral("ok"));

        Q_UNUSED(dropGuard);
    }

    void localPython3SqliteFallbackProbe() {
        const QString python3 = QStandardPaths::findExecutable(QStringLiteral("python3"));
        if (python3.isEmpty())
            QSKIP("python3 not available in PATH; skipping SQLite SSH python3 fallback probe.");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = QDir(dir.path()).filePath(QStringLiteral("ssh-fallback.db"));

        const QString script = QStringLiteral(
            "import json, sqlite3, sys\n"
            "conn = sqlite3.connect(sys.argv[1])\n"
            "cur = conn.cursor()\n"
            "cur.execute('CREATE TABLE IF NOT EXISTS t_probe(id INTEGER PRIMARY KEY, v TEXT)')\n"
            "cur.execute(\"INSERT INTO t_probe(id, v) VALUES(1, 'py-ok')\")\n"
            "conn.commit()\n"
            "rows = cur.execute('SELECT id, v FROM t_probe').fetchall()\n"
            "conn.close()\n"
            "print(json.dumps(rows))\n");

        QProcess proc;
        const QStringList args = QStringList{QStringLiteral("-c"), script, dbPath};
        proc.start(python3, args);
        QVERIFY(proc.waitForStarted(5000));
        QVERIFY(proc.waitForFinished(10000));
        QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
        QCOMPARE(proc.exitCode(), 0);

        const QByteArray out = proc.readAllStandardOutput().trimmed();
        QVERIFY2(out.contains("py-ok"), out.constData());
        QCOMPARE(normalizeRemoteSqlitePathOverSsh(QStringLiteral("  /var/lib/data/app.db  ")),
                 QStringLiteral("/var/lib/data/app.db"));
    }

    void mqCommandBuilderContracts() {
        const MqValidatedCommand kafkaStatus = buildKafkaStatusCommand();
        QVERIFY(kafkaStatus.valid);
        QVERIFY(!kafkaStatus.writes);
        QVERIFY(kafkaStatus.commandText.contains(QStringLiteral("status")));

        const MqValidatedCommand kafkaTopics = buildKafkaTopicsCommand();
        QVERIFY(kafkaTopics.valid);
        QVERIFY(kafkaTopics.commandText.contains(QStringLiteral("topics")));

        const MqValidatedCommand rmqOverview = buildRabbitMqOverviewCommand();
        QVERIFY(rmqOverview.valid);
        QCOMPARE(rmqOverview.httpPath, QByteArrayLiteral("/api/overview"));

        const MqValidatedCommand rmqVhosts = buildRabbitMqVhostsCommand();
        QVERIFY(rmqVhosts.valid);
        QCOMPARE(rmqVhosts.httpPath, QByteArrayLiteral("/api/vhosts"));

        RabbitMqTopologyRequest topoReq;
        topoReq.vhost = QStringLiteral("/");
        topoReq.resource = QStringLiteral("bindings");
        const MqValidatedCommand rmqTopo = buildRabbitMqTopologyCommand(topoReq);
        QVERIFY(rmqTopo.valid);

        RabbitMqDlqReplaySpec dlqSpec;
        dlqSpec.vhost = QStringLiteral("/");
        dlqSpec.dlqName = QStringLiteral("orders.dlq");
        dlqSpec.targetExchange = QStringLiteral("orders.ex");
        dlqSpec.targetRoutingKey = QStringLiteral("orders.retry");
        dlqSpec.count = 5;
        const MqValidatedCommand rmqReplayRo = buildRabbitMqDlqReplayCommand(true, dlqSpec);
        QVERIFY(!rmqReplayRo.valid);
        const MqValidatedCommand rmqReplayRw = buildRabbitMqDlqReplayCommand(false, dlqSpec);
        QVERIFY(rmqReplayRw.valid);

        RocketMqDlqSpec rocketDlq;
        rocketDlq.consumerGroup = QStringLiteral("group_orders");
        rocketDlq.targetTopic = QStringLiteral("orders_retry");
        rocketDlq.count = 4;
        rocketDlq.replay = true;
        const MqValidatedCommand rocketDlqCmd = buildRocketMqDlqCommand(false, rocketDlq);
        QVERIFY(rocketDlqCmd.valid);

        RocketMqTraceSpec traceSpec;
        traceSpec.topic = QStringLiteral("orders");
        traceSpec.msgId = QStringLiteral("0A0B0C0D000018B4AAC200000001");
        const MqValidatedCommand rocketTraceCmd = buildRocketMqTraceCommand(traceSpec);
        QVERIFY(rocketTraceCmd.valid);

        QVERIFY(requiresGaussDbSm3AuthDriver(QStringLiteral("Invalid authentication method: sm3")));
    }

    void liveGaussDbCompatibilityAndJarResolution() {
        const std::optional<ConnectionProfile> opt =
            loadLiveProfile("QUESAIL_LIVE_GAUSSDB", DatabaseKind::GaussDb, QStringLiteral("gaussdb"), QStringLiteral("postgres"));
        if (!opt.has_value())
            QSKIP("QUESAIL_LIVE_GAUSSDB_PORT not set.");
        if (!availableDrivers().contains(DatabaseKind::GaussDb))
            QSKIP("GaussDB driver not available in this build.");

        const ConnectionProfile profile = *opt;
        if (!profile.jdbcDriverJar.trimmed().isEmpty()) {
            const QFileInfo jarInfo(profile.jdbcDriverJar.trimmed());
            QVERIFY2(jarInfo.exists() && jarInfo.isFile(),
                     qPrintable(QStringLiteral("Configured QUESAIL_LIVE_GAUSSDB_JAR does not exist: %1")
                                    .arg(profile.jdbcDriverJar)));
        }

        std::unique_ptr<Database> db = connectDatabase(profile);
        QVERIFY(db != nullptr && db->healthy());

        const auto cancel = cancellation();
        const QueryLimits lim = boundedLimits();

        const QueryResult verRes = db->execute(QStringLiteral("SELECT version();"), lim, cancel);
        QVERIFY2(verRes.error.isEmpty(), qPrintable(verRes.error));
        QVERIFY(!verRes.rows.isEmpty());

        const QueryResult modeRes = db->execute(QStringLiteral("SHOW sql_compatibility;"), lim, cancel);
        QVERIFY2(modeRes.error.isEmpty(), qPrintable(modeRes.error));
        QVERIFY(!modeRes.rows.isEmpty() && !modeRes.rows.at(0).isEmpty());

        const QString mode = modeRes.rows.at(0).at(0).toString().trimmed().toUpper();
        const QSet<QString> allowed = {
            QStringLiteral("A"),
            QStringLiteral("B"),
            QStringLiteral("C"),
            QStringLiteral("PG"),
            QStringLiteral("M"),
        };
        QVERIFY2(allowed.contains(mode),
                 qPrintable(QStringLiteral("Unexpected GaussDB sql_compatibility mode: %1").arg(mode)));
    }

    void liveClickHouseAlterTableLifecycle() {
        const std::optional<ConnectionProfile> opt =
            loadLiveProfile("QUESAIL_LIVE_CLICKHOUSE", DatabaseKind::ClickHouse, QStringLiteral("default"), QStringLiteral("default"));
        if (!opt.has_value())
            QSKIP("QUESAIL_LIVE_CLICKHOUSE_PORT not set.");
        if (!availableDrivers().contains(DatabaseKind::ClickHouse))
            QSKIP("ClickHouse driver not available in this build.");

        std::unique_ptr<Database> db = connectDatabase(*opt);
        QVERIFY(db != nullptr && db->healthy());

        const auto cancel = cancellation();
        const QueryLimits lim = boundedLimits();
        const QString table = uniqueTempTableName("ch_alter");
        const QString qTable = quoteIdentifier(table, DatabaseKind::ClickHouse);
        const auto dropGuard = qScopeGuard([&]() {
            execBestEffort(*db, QStringLiteral("DROP TABLE IF EXISTS %1").arg(qTable), cancel);
        });

        const QueryResult createRes = db->execute(
            QStringLiteral("CREATE TABLE %1 (id Int32, ts DateTime) ENGINE = MergeTree() ORDER BY id").arg(qTable),
            lim, cancel);
        QVERIFY2(createRes.error.isEmpty(), qPrintable(createRes.error));

        const QueryResult addColRes = db->execute(
            QStringLiteral("ALTER TABLE %1 ADD COLUMN note String DEFAULT ''").arg(qTable),
            lim, cancel);
        QVERIFY2(addColRes.error.isEmpty(), qPrintable(addColRes.error));

        const QueryResult commentRes = db->execute(
            QStringLiteral("ALTER TABLE %1 COMMENT COLUMN note 'ext_live_comment'").arg(qTable),
            lim, cancel);
        QVERIFY2(commentRes.error.isEmpty(), qPrintable(commentRes.error));

        const QueryResult ttlRes = db->execute(
            QStringLiteral("ALTER TABLE %1 MODIFY TTL ts + INTERVAL 30 DAY").arg(qTable),
            lim, cancel);
        QVERIFY2(ttlRes.error.isEmpty(), qPrintable(ttlRes.error));

        const QueryResult descRes = db->execute(QStringLiteral("DESCRIBE TABLE %1").arg(qTable), lim, cancel);
        QVERIFY2(descRes.error.isEmpty(), qPrintable(descRes.error));
        QVERIFY(containsTextCaseInsensitive(descRes, QStringLiteral("note")));
        QVERIFY(containsTextCaseInsensitive(descRes, QStringLiteral("ext_live_comment")));

        Q_UNUSED(dropGuard);
    }

    void liveDorisAlterTableLifecycle() {
        const std::optional<ConnectionProfile> opt =
            loadLiveProfile("QUESAIL_LIVE_DORIS", DatabaseKind::Doris, QStringLiteral("root"), QString());
        if (!opt.has_value())
            QSKIP("QUESAIL_LIVE_DORIS_PORT not set.");
        if (!availableDrivers().contains(DatabaseKind::Doris))
            QSKIP("Doris driver not available in this build.");

        std::unique_ptr<Database> db = connectDatabase(*opt);
        QVERIFY(db != nullptr && db->healthy());

        const auto cancel = cancellation();
        const QueryLimits lim = boundedLimits();
        const QString table = uniqueTempTableName("doris_alter");
        const QString qTable = quoteIdentifier(table, DatabaseKind::Doris);
        const auto dropGuard = qScopeGuard([&]() {
            execBestEffort(*db, QStringLiteral("DROP TABLE IF EXISTS %1").arg(qTable), cancel);
        });

        const QueryResult createRes = db->execute(
            QStringLiteral(
                "CREATE TABLE %1 (id INT NOT NULL, label VARCHAR(32)) "
                "DUPLICATE KEY(id) DISTRIBUTED BY HASH(id) BUCKETS 1 "
                "PROPERTIES (\"replication_num\" = \"1\")")
                .arg(qTable),
            lim, cancel);
        QVERIFY2(createRes.error.isEmpty(), qPrintable(createRes.error));

        const QueryResult addColRes = db->execute(
            QStringLiteral("ALTER TABLE %1 ADD COLUMN note VARCHAR(64) DEFAULT '' COMMENT 'doris_live_col'").arg(qTable),
            lim, cancel);
        QVERIFY2(addColRes.error.isEmpty(), qPrintable(addColRes.error));

        const QueryResult showCols = db->execute(
            QStringLiteral("SHOW FULL COLUMNS FROM %1").arg(qTable),
            lim, cancel);
        QVERIFY2(showCols.error.isEmpty(), qPrintable(showCols.error));
        QVERIFY(containsTextCaseInsensitive(showCols, QStringLiteral("note")));

        Q_UNUSED(dropGuard);
    }

    void liveKafkaStatusAndTopics() {
        const std::optional<ConnectionProfile> opt =
            loadLiveProfile("QUESAIL_LIVE_KAFKA", DatabaseKind::Kafka, QString(), QString());
        if (!opt.has_value())
            QSKIP("QUESAIL_LIVE_KAFKA_PORT not set.");
        if (!availableDrivers().contains(DatabaseKind::Kafka))
            QSKIP("Kafka driver not available in this build.");

        std::unique_ptr<Database> db = connectDatabase(*opt);
        QVERIFY(db != nullptr && db->healthy());

        const auto cancel = cancellation();
        const QueryLimits lim = boundedLimits();

        const MqValidatedCommand statusCmd = buildKafkaStatusCommand();
        QVERIFY(statusCmd.valid);
        const QueryResult statusRes = db->execute(statusCmd.commandText, lim, cancel);
        QVERIFY2(statusRes.error.isEmpty(), qPrintable(statusRes.error));

        const MqValidatedCommand topicsCmd = buildKafkaTopicsCommand();
        QVERIFY(topicsCmd.valid);
        const QueryResult topicsRes = db->execute(topicsCmd.commandText, lim, cancel);
        QVERIFY2(topicsRes.error.isEmpty(), qPrintable(topicsRes.error));
    }

    void liveRabbitMqStatusAndVhosts() {
        const std::optional<ConnectionProfile> opt =
            loadLiveProfile("QUESAIL_LIVE_RABBITMQ", DatabaseKind::RabbitMq, QStringLiteral("quesail"), QString());
        if (!opt.has_value())
            QSKIP("QUESAIL_LIVE_RABBITMQ_PORT not set.");
        if (!availableDrivers().contains(DatabaseKind::RabbitMq))
            QSKIP("RabbitMQ driver not available in this build.");

        std::unique_ptr<Database> db = connectDatabase(*opt);
        QVERIFY(db != nullptr && db->healthy());

        const auto cancel = cancellation();
        const QueryLimits lim = boundedLimits();

        const MqValidatedCommand overviewCmd = buildRabbitMqOverviewCommand();
        QVERIFY(overviewCmd.valid);
        const QueryResult overviewRes = db->execute(overviewCmd.commandText, lim, cancel);
        QVERIFY2(overviewRes.error.isEmpty(), qPrintable(overviewRes.error));
        const QVector<MqNodeEntry> nodes = parseMqStatusResult(DatabaseKind::RabbitMq, overviewRes);
        Q_UNUSED(nodes);

        const MqValidatedCommand vhostsCmd = buildRabbitMqVhostsCommand();
        QVERIFY(vhostsCmd.valid);
        const QueryResult vhostsRes = db->execute(vhostsCmd.commandText, lim, cancel);
        QVERIFY2(vhostsRes.error.isEmpty(), qPrintable(vhostsRes.error));
    }
};

QTEST_GUILESS_MAIN(ExtendedLiveRegressionTest)
#include "extended_live_regression_test.moc"
