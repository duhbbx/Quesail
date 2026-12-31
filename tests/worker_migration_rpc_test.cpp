#include "quesail/migration_runtime.hpp"
#include "quesail/worker_protocol.hpp"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <sqlite3.h>

namespace {

void execSqlite(const QString &dbPath, const QString &sql) {
    sqlite3 *db = nullptr;
    QCOMPARE(sqlite3_open(dbPath.toUtf8().constData(), &db), SQLITE_OK);
    char *errMsg = nullptr;
    const int rc = sqlite3_exec(db, sql.toUtf8().constData(), nullptr, nullptr, &errMsg);
    if (rc != SQLITE_OK) {
        const QString err = QString::fromUtf8(errMsg ? errMsg : "sqlite3_exec failed");
        sqlite3_free(errMsg);
        sqlite3_close(db);
        QFAIL(qPrintable(err));
    }
    sqlite3_close(db);
}

int querySqliteInt(const QString &dbPath, const QString &sql) {
    sqlite3 *db = nullptr;
    if (sqlite3_open(dbPath.toUtf8().constData(), &db) != SQLITE_OK)
        return -1;
    sqlite3_stmt *stmt = nullptr;
    int val = -1;
    if (sqlite3_prepare_v2(db, sql.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        val = sqlite3_column_int(stmt, 0);
    }
    if (stmt)
        sqlite3_finalize(stmt);
    sqlite3_close(db);
    return val;
}

} // namespace

class WorkerMigrationRpcTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        quesail::installMigrationRuntimeHooks();
    }

    void sqlBatchAssessAndLiveMigrationRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString srcDb = QDir(dir.path()).filePath(QStringLiteral("src_mig.sqlite"));
        const QString tgtDb = QDir(dir.path()).filePath(QStringLiteral("tgt_mig.sqlite"));
        execSqlite(srcDb, QStringLiteral(
            "CREATE TABLE departments (id INTEGER PRIMARY KEY, name TEXT NOT NULL);"
            "CREATE TABLE employees (id INTEGER PRIMARY KEY, dept_id INTEGER NOT NULL REFERENCES departments(id), full_name TEXT);"
            "INSERT INTO departments VALUES (1, 'Engineering'), (2, 'Platform');"
            "INSERT INTO employees VALUES (10, 1, 'Alice'), (11, 2, 'Bob'), (12, 1, 'Carol');"));
        execSqlite(tgtDb, QStringLiteral("SELECT 1;"));

        const QString socketPath = QDir(dir.path()).filePath(QStringLiteral("worker.sock"));
        quesail::WorkerServerConfig cfg;
        cfg.socketPath = socketPath;
        quesail::WorkerRpcServer server(cfg);
        QString startErr;
        QVERIFY2(server.start(&startErr), qPrintable(startErr));

        QLocalSocket sock;
        sock.connectToServer(socketPath);
        QElapsedTimer connTimer;
        connTimer.start();
        while (sock.state() != QLocalSocket::ConnectedState && connTimer.elapsed() < 3000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QCOMPARE(sock.state(), QLocalSocket::ConnectedState);

        auto callRpc = [&](const QString &id, const QString &method, const QJsonObject &params) -> QJsonObject {
            const QJsonObject req{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), id},
                {QStringLiteral("method"), method},
                {QStringLiteral("params"), params},
            };
            const QByteArray frame = quesail::encodeWorkerRpcFrame(QJsonDocument(req).toJson(QJsonDocument::Compact));
            sock.write(frame);
            sock.flush();
            QByteArray buffer;
            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < 15000) {
                buffer.append(sock.readAll());
                QByteArray payload;
                QString parseErr;
                const auto st = quesail::tryDecodeWorkerRpcFrame(buffer, payload, &parseErr);
                if (st == quesail::WorkerFrameDecodeStatus::Ok)
                    return QJsonDocument::fromJson(payload).object();
                if (st != quesail::WorkerFrameDecodeStatus::Incomplete) {
                    QTest::qFail(qPrintable(QStringLiteral("decode RPC frame failed: %1").arg(parseErr)), __FILE__, __LINE__);
                    return {};
                }
                QEventLoop loop;
                QObject::connect(&sock, &QLocalSocket::readyRead, &loop, &QEventLoop::quit);
                QObject::connect(&sock, &QLocalSocket::disconnected, &loop, &QEventLoop::quit);
                QTimer::singleShot(100, &loop, &QEventLoop::quit);
                if (sock.bytesAvailable() == 0 && sock.state() == QLocalSocket::ConnectedState)
                    loop.exec();
            }
            QTest::qFail("timeout waiting for worker RPC response", __FILE__, __LINE__);
            return {};
        };

        // 1. worker.sql_batch_assess (Oracle -> PostgreSQL with Portable + topologicalSchema)
        const QJsonObject assessResp = callRpc(
            QStringLiteral("batch-1"),
            QStringLiteral("worker.sql_batch_assess"),
            QJsonObject{
                {QStringLiteral("sourceDriver"), QStringLiteral("oracle")},
                {QStringLiteral("targetDriver"), QStringLiteral("postgresql")},
                {QStringLiteral("mode"), QStringLiteral("portable")},
                {QStringLiteral("enableCanonicalMatrix"), true},
                {QStringLiteral("topologicalSchema"), true},
                {QStringLiteral("items"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("fileName"), QStringLiteral("app_queries.sql")},
                        {QStringLiteral("sql"), QStringLiteral(
                            "CREATE TABLE users (id NUMBER(10) PRIMARY KEY, name VARCHAR2(50));\n"
                            "SELECT NVL(name, 'anon') FROM users;\n"
                            "SELECT 1 FROM DUAL;\n")},
                    },
                }},
            });
        QVERIFY2(!assessResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(assessResp).toJson(QJsonDocument::Compact))));
        const QJsonObject assessRes = assessResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(assessRes.value(QStringLiteral("totalFiles")).toInt(), 1);
        QCOMPARE(assessRes.value(QStringLiteral("totalStatements")).toInt(), 3);
        QVERIFY(assessRes.value(QStringLiteral("compatibilityScore")).toInt() > 0);
        QCOMPARE(assessRes.value(QStringLiteral("items")).toArray().size(), 3);
        QVERIFY(!assessRes.value(QStringLiteral("combinedTargetSql")).toString().isEmpty());
        QVERIFY(assessRes.value(QStringLiteral("topological")).toObject().value(QStringLiteral("stages")).toArray().size() >= 1);

        // 2. worker.migration_schemas
        const QJsonObject srcProf{
            {QStringLiteral("driver"), QStringLiteral("sqlite")},
            {QStringLiteral("name"), QStringLiteral("src_sqlite")},
            {QStringLiteral("database"), srcDb},
        };
        const QJsonObject tgtProf{
            {QStringLiteral("driver"), QStringLiteral("sqlite")},
            {QStringLiteral("name"), QStringLiteral("tgt_sqlite")},
            {QStringLiteral("database"), tgtDb},
        };
        const QJsonObject schemaResp = callRpc(
            QStringLiteral("schemas-1"),
            QStringLiteral("worker.migration_schemas"),
            QJsonObject{{QStringLiteral("profile"), srcProf}});
        QVERIFY(!schemaResp.contains(QStringLiteral("error")));
        QVERIFY(!schemaResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("schemas")).toArray().isEmpty());

        // 3. worker.migration_assess
        const QJsonObject migAssess = callRpc(
            QStringLiteral("mig-assess-1"),
            QStringLiteral("worker.migration_assess"),
            QJsonObject{
                {QStringLiteral("sourceProfile"), srcProf},
                {QStringLiteral("targetProfile"), tgtProf},
                {QStringLiteral("sourceSchemas"), QJsonArray{QStringLiteral("main")}},
                {QStringLiteral("targetSchema"), QStringLiteral("main")},
            });
        QVERIFY2(!migAssess.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(migAssess).toJson(QJsonDocument::Compact))));
        const QJsonObject migAssessRes = migAssess.value(QStringLiteral("result")).toObject();
        QVERIFY(!migAssessRes.value(QStringLiteral("preChecks")).toArray().isEmpty());
        QVERIFY(migAssessRes.value(QStringLiteral("reportHtml")).toString().contains(QStringLiteral("<html"), Qt::CaseInsensitive));

        // 4. worker.migration_plan
        const QJsonObject migPlan = callRpc(
            QStringLiteral("mig-plan-1"),
            QStringLiteral("worker.migration_plan"),
            QJsonObject{
                {QStringLiteral("sourceProfile"), srcProf},
                {QStringLiteral("targetProfile"), tgtProf},
                {QStringLiteral("sourceSchemas"), QJsonArray{QStringLiteral("main")}},
                {QStringLiteral("targetSchema"), QStringLiteral("main")},
            });
        QVERIFY(!migPlan.contains(QStringLiteral("error")));
        const QJsonObject migPlanRes = migPlan.value(QStringLiteral("result")).toObject();
        QCOMPARE(migPlanRes.value(QStringLiteral("objects")).toArray().size(), 2);
        QVERIFY(migPlanRes.value(QStringLiteral("combinedDdl")).toString().contains(QStringLiteral("departments")));

        // 5. worker.migration_execute (dryRun=false)
        const QJsonObject migExec = callRpc(
            QStringLiteral("mig-exec-1"),
            QStringLiteral("worker.migration_execute"),
            QJsonObject{
                {QStringLiteral("sourceProfile"), srcProf},
                {QStringLiteral("targetProfile"), tgtProf},
                {QStringLiteral("sourceSchemas"), QJsonArray{QStringLiteral("main")}},
                {QStringLiteral("targetSchema"), QStringLiteral("main")},
                {QStringLiteral("dryRun"), false},
            });
        QVERIFY2(!migExec.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(migExec).toJson(QJsonDocument::Compact))));
        const QJsonObject migExecRes = migExec.value(QStringLiteral("result")).toObject();
        QCOMPARE(migExecRes.value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(migExecRes.value(QStringLiteral("totalRowsMigrated")).toInt(), 5);
        QCOMPARE(querySqliteInt(tgtDb, QStringLiteral("SELECT COUNT(*) FROM departments")), 2);
        QCOMPARE(querySqliteInt(tgtDb, QStringLiteral("SELECT COUNT(*) FROM employees")), 3);

        server.stop();
    }
};

QTEST_MAIN(WorkerMigrationRpcTest)
#include "worker_migration_rpc_test.moc"
