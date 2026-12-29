// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/sqlite_ssh_python_fallback.hpp"
#include "../src/drivers/sqlite_ssh_protocol.hpp"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

namespace {
class WorkerProcess {
public:
    QProcess proc;
    int nextId = 1;

    bool startPython(const QString &pythonBin, const QProcessEnvironment &env = QProcessEnvironment::systemEnvironment()) {
        proc.setProcessEnvironment(env);
        const QByteArray script = quesail::sqlite_worker::pythonStdioV1Script();
        QStringList args;
        args << QStringLiteral("-u") << QStringLiteral("-c") << QString::fromUtf8(script);
        proc.start(pythonBin, args);
        return proc.waitForStarted(5000);
    }

    bool startShellCommand(const QString &shBin, const QByteArray &cmd,
                           const QProcessEnvironment &env = QProcessEnvironment::systemEnvironment()) {
        proc.setProcessEnvironment(env);
        QStringList args;
        args << QStringLiteral("-c") << QString::fromUtf8(cmd);
        proc.start(shBin, args);
        return proc.waitForStarted(5000);
    }

    QJsonObject exchange(QJsonObject req) {
        const int id = nextId++;
        req.insert(QStringLiteral("id"), id);
        const QByteArray payload = quesail::sqlite_worker::line(req);
        proc.write(payload);
        proc.waitForBytesWritten(5000);
        QByteArray buffer;
        while (!buffer.contains('\n')) {
            if (!proc.waitForReadyRead(5000)) {
                return QJsonObject{{QStringLiteral("error"),
                                    QStringLiteral("timeout reading reply; stderr=") +
                                        QString::fromUtf8(proc.readAllStandardError())}};
            }
            buffer += proc.readAllStandardOutput();
        }
        const int nl = int(buffer.indexOf('\n'));
        const QJsonObject resp = quesail::sqlite_worker::parse(buffer.left(nl));
        if (resp.value(QStringLiteral("id")).toInt() != id) {
            return QJsonObject{{QStringLiteral("error"), QStringLiteral("mismatched response id")}};
        }
        return resp;
    }

    void finish() {
        proc.closeWriteChannel();
        proc.waitForFinished(5000);
        if (proc.state() != QProcess::NotRunning) {
            proc.kill();
            proc.waitForFinished(2000);
        }
    }
};

void createEmptyFile(const QString &path) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.close();
}
} // namespace

class SqliteSshFallbackTest : public QObject {
    Q_OBJECT

private slots:
    void buildRemoteLaunchCommandStructure() {
        const QByteArray cmd = quesail::sqlite_worker::buildRemoteLaunchCommand(QStringLiteral("LegacyApp"));
        QVERIFY(cmd.contains("quesail-sqlite-worker --stdio-v1"));
        QVERIFY(cmd.contains("legacyapp-sqlite-worker --stdio-v1"));
        QVERIFY(cmd.contains("python3 -u -c \"import base64;exec(base64.b64decode('"));
        QVERIFY(cmd.contains("exit 127"));

        const QByteArray sanitized = quesail::sqlite_worker::buildRemoteLaunchCommand(QStringLiteral("Bad;Name$(id)"));
        QVERIFY(!sanitized.contains("bad;name"));
        QVERIFY(!sanitized.contains("Bad;Name"));
        // Verify shell metacharacters are stripped from the legacy worker prefix.
        QVERIFY(!sanitized.contains("$(id)"));
        QVERIFY(sanitized.contains("badnameid-sqlite-worker --stdio-v1"));
    }

    void endToEndWireProtocol() {
        const QString pythonBin = QStandardPaths::findExecutable(QStringLiteral("python3"));
        if (pythonBin.isEmpty()) QSKIP("python3 not found on PATH");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("sample.db"));
        const QString extraPath = dir.filePath(QStringLiteral("extra.db"));
        createEmptyFile(dbPath);
        createEmptyFile(extraPath);

        WorkerProcess worker;
        QVERIFY(worker.startPython(pythonBin));

        // 1. open read-write
        const QJsonObject openResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("path"), dbPath},
            {QStringLiteral("readOnly"), false},
        });
        QVERIFY2(openResp.value(QStringLiteral("error")).toString().isEmpty(),
                 qPrintable(openResp.value(QStringLiteral("error")).toString()));
        const QString version = openResp.value(QStringLiteral("version")).toString();
        QVERIFY(version.startsWith(QStringLiteral("SQLite ")));
        QVERIFY(version.contains(QStringLiteral("(python3-fallback)")));
        QCOMPARE(openResp.value(QStringLiteral("active")).toBool(), false);

        // 2. CREATE TABLE
        const QJsonObject createResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("sql"), QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, n INTEGER, r REAL, t TEXT, b BLOB, z TEXT)")},
            {QStringLiteral("parameters"), QJsonArray()},
            {QStringLiteral("maxRows"), 100},
            {QStringLiteral("maxBytes"), 65536},
            {QStringLiteral("maxCell"), 4096},
        });
        QVERIFY2(createResp.value(QStringLiteral("error")).toString().isEmpty(),
                 qPrintable(createResp.value(QStringLiteral("error")).toString()));
        QCOMPARE(createResp.value(QStringLiteral("changed")).toString(), QStringLiteral("0"));

        // 3. INSERT with bound null, int64, float, utf-8 text, blob
        const qlonglong bigInt = 9007199254740993LL;
        const double realVal = 3.141592653589793;
        const QString utf8Text = QStringLiteral("你好，SQLite fallback 🚀");
        QByteArray blobVal;
        blobVal.append('\x00');
        blobVal.append('\x01');
        blobVal.append('\x7f');
        blobVal.append(char(0x80));
        blobVal.append(char(0xff));
        blobVal.append("bin");

        QJsonArray params;
        params.append(quesail::sqlite_worker::encode(QVariant::fromValue<qlonglong>(bigInt)));
        params.append(quesail::sqlite_worker::encode(QVariant(realVal)));
        params.append(quesail::sqlite_worker::encode(QVariant(utf8Text)));
        params.append(quesail::sqlite_worker::encode(QVariant(blobVal)));
        params.append(quesail::sqlite_worker::encode(QVariant()));

        const QJsonObject insResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("sql"), QStringLiteral("INSERT INTO items (n, r, t, b, z) VALUES (?, ?, ?, ?, ?)")},
            {QStringLiteral("parameters"), params},
            {QStringLiteral("maxRows"), 100},
            {QStringLiteral("maxBytes"), 65536},
            {QStringLiteral("maxCell"), 4096},
        });
        QVERIFY2(insResp.value(QStringLiteral("error")).toString().isEmpty(),
                 qPrintable(insResp.value(QStringLiteral("error")).toString()));
        QCOMPARE(insResp.value(QStringLiteral("changed")).toString(), QStringLiteral("1"));

        // 4. SELECT decoded through quesail::sqlite_worker::decode(...)
        const QJsonObject selResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("sql"), QStringLiteral("SELECT n, r, t, b, z FROM items")},
            {QStringLiteral("parameters"), QJsonArray()},
            {QStringLiteral("maxRows"), 100},
            {QStringLiteral("maxBytes"), 65536},
            {QStringLiteral("maxCell"), 4096},
        });
        QVERIFY2(selResp.value(QStringLiteral("error")).toString().isEmpty(),
                 qPrintable(selResp.value(QStringLiteral("error")).toString()));
        const QJsonArray cols = selResp.value(QStringLiteral("columns")).toArray();
        const QJsonArray types = selResp.value(QStringLiteral("types")).toArray();
        QCOMPARE(int(cols.size()), 5);
        QCOMPARE(int(types.size()), 5);
        const QJsonArray rows = selResp.value(QStringLiteral("rows")).toArray();
        QCOMPARE(int(rows.size()), 1);
        const QJsonArray row = rows.at(0).toArray();
        const QVariant gotInt = quesail::sqlite_worker::decode(row.at(0));
        const QVariant gotReal = quesail::sqlite_worker::decode(row.at(1));
        const QVariant gotText = quesail::sqlite_worker::decode(row.at(2));
        const QVariant gotBlob = quesail::sqlite_worker::decode(row.at(3));
        const QVariant gotNull = quesail::sqlite_worker::decode(row.at(4));
        QCOMPARE(gotInt.userType(), int(QMetaType::LongLong));
        QCOMPARE(gotInt.toLongLong(), bigInt);
        QCOMPARE(gotReal.userType(), int(QMetaType::Double));
        QVERIFY(qAbs(gotReal.toDouble() - realVal) < 1e-12);
        QCOMPARE(gotText.toString(), utf8Text);
        QCOMPARE(gotBlob.toByteArray(), blobVal);
        QVERIFY(!gotNull.isValid() || gotNull.isNull());
        QCOMPARE(selResp.value(QStringLiteral("truncated")).toBool(), false);
        QCOMPARE(selResp.value(QStringLiteral("cellTruncated")).toBool(), false);

        // 5. Insert 4 more rows and test maxRows truncation
        for (int i = 0; i < 4; ++i) {
            QJsonArray p;
            p.append(quesail::sqlite_worker::encode(QVariant::fromValue<qlonglong>(i)));
            const QJsonObject r = worker.exchange(QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("query")},
                {QStringLiteral("sql"), QStringLiteral("INSERT INTO items (n, t) VALUES (?, 'row')")},
                {QStringLiteral("parameters"), p},
                {QStringLiteral("maxRows"), 100},
                {QStringLiteral("maxBytes"), 65536},
                {QStringLiteral("maxCell"), 4096},
            });
            QVERIFY(r.value(QStringLiteral("error")).toString().isEmpty());
        }
        const QJsonObject truncResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("sql"), QStringLiteral("SELECT id FROM items ORDER BY id")},
            {QStringLiteral("parameters"), QJsonArray()},
            {QStringLiteral("maxRows"), 2},
            {QStringLiteral("maxBytes"), 65536},
            {QStringLiteral("maxCell"), 4096},
        });
        QCOMPARE(int(truncResp.value(QStringLiteral("rows")).toArray().size()), 2);
        QCOMPARE(truncResp.value(QStringLiteral("truncated")).toBool(), true);

        // 6. maxCell truncation on UTF-8 text and blob
        const QJsonObject clipResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("sql"), QStringLiteral("SELECT t, b FROM items WHERE id = 1")},
            {QStringLiteral("parameters"), QJsonArray()},
            {QStringLiteral("maxRows"), 10},
            {QStringLiteral("maxBytes"), 65536},
            {QStringLiteral("maxCell"), 5},
        });
        QVERIFY(clipResp.value(QStringLiteral("error")).toString().isEmpty());
        QCOMPARE(clipResp.value(QStringLiteral("cellTruncated")).toBool(), true);
        const QJsonArray clipRow = clipResp.value(QStringLiteral("rows")).toArray().at(0).toArray();
        QVERIFY(quesail::sqlite_worker::decode(clipRow.at(0)).toString().toUtf8().size() <= 5);
        QCOMPARE(int(quesail::sqlite_worker::decode(clipRow.at(1)).toByteArray().size()), 5);

        // 7. ATTACH denial
        const QString attachSql = QStringLiteral("ATTACH DATABASE '%1' AS extra").arg(QString(extraPath).replace('\'', "''"));
        const QJsonObject attachResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("sql"), attachSql},
            {QStringLiteral("parameters"), QJsonArray()},
            {QStringLiteral("maxRows"), 10},
            {QStringLiteral("maxBytes"), 65536},
            {QStringLiteral("maxCell"), 4096},
        });
        QVERIFY(!attachResp.value(QStringLiteral("error")).toString().isEmpty());

        // 8. Transaction active flag tracking
        const QJsonObject beginResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("sql"), QStringLiteral("BEGIN")},
            {QStringLiteral("parameters"), QJsonArray()},
            {QStringLiteral("maxRows"), 10},
            {QStringLiteral("maxBytes"), 65536},
            {QStringLiteral("maxCell"), 4096},
        });
        QVERIFY(beginResp.value(QStringLiteral("error")).toString().isEmpty());
        QCOMPARE(beginResp.value(QStringLiteral("active")).toBool(), true);

        const QJsonObject rollbackResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("query")},
            {QStringLiteral("sql"), QStringLiteral("ROLLBACK")},
            {QStringLiteral("parameters"), QJsonArray()},
            {QStringLiteral("maxRows"), 10},
            {QStringLiteral("maxBytes"), 65536},
            {QStringLiteral("maxCell"), 4096},
        });
        QVERIFY(rollbackResp.value(QStringLiteral("error")).toString().isEmpty());
        QCOMPARE(rollbackResp.value(QStringLiteral("active")).toBool(), false);

        // 9. close
        const QJsonObject closeResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("close")},
        });
        QVERIFY(closeResp.value(QStringLiteral("error")).toString().isEmpty());
        QCOMPARE(closeResp.value(QStringLiteral("active")).toBool(), false);
        worker.finish();
        QCOMPARE(worker.proc.exitCode(), 0);
    }

    void readOnlyAndPathSecurityChecks() {
        const QString pythonBin = QStandardPaths::findExecutable(QStringLiteral("python3"));
        if (pythonBin.isEmpty()) QSKIP("python3 not found on PATH");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString allowedDir = dir.filePath(QStringLiteral("allowed"));
        QVERIFY(QDir().mkpath(allowedDir));
        const QString insideDb = QDir(allowedDir).filePath(QStringLiteral("inside.db"));
        const QString outsideDb = dir.filePath(QStringLiteral("outside.db"));
        createEmptyFile(insideDb);
        createEmptyFile(outsideDb);

        // Populate insideDb with a table first via rw worker
        {
            WorkerProcess rw;
            QVERIFY(rw.startPython(pythonBin));
            const QJsonObject o = rw.exchange(QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("open")},
                {QStringLiteral("path"), insideDb},
                {QStringLiteral("readOnly"), false},
            });
            QVERIFY(o.value(QStringLiteral("error")).toString().isEmpty());
            const QJsonObject c = rw.exchange(QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("query")},
                {QStringLiteral("sql"), QStringLiteral("CREATE TABLE t (x INTEGER)")},
                {QStringLiteral("parameters"), QJsonArray()},
                {QStringLiteral("maxRows"), 10},
                {QStringLiteral("maxBytes"), 65536},
                {QStringLiteral("maxCell"), 4096},
            });
            QVERIFY(c.value(QStringLiteral("error")).toString().isEmpty());
            rw.exchange(QJsonObject{{QStringLiteral("operation"), QStringLiteral("close")}});
            rw.finish();
        }

        // readOnly write rejection
        {
            WorkerProcess ro;
            QVERIFY(ro.startPython(pythonBin));
            const QJsonObject o = ro.exchange(QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("open")},
                {QStringLiteral("path"), insideDb},
                {QStringLiteral("readOnly"), true},
            });
            QVERIFY(o.value(QStringLiteral("error")).toString().isEmpty());
            const QJsonObject w = ro.exchange(QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("query")},
                {QStringLiteral("sql"), QStringLiteral("INSERT INTO t (x) VALUES (1)")},
                {QStringLiteral("parameters"), QJsonArray()},
                {QStringLiteral("maxRows"), 10},
                {QStringLiteral("maxBytes"), 65536},
                {QStringLiteral("maxCell"), 4096},
            });
            QVERIFY(!w.value(QStringLiteral("error")).toString().isEmpty());
            ro.exchange(QJsonObject{{QStringLiteral("operation"), QStringLiteral("close")}});
            ro.finish();
        }

        // invalid relative path rejection
        {
            WorkerProcess rel;
            QVERIFY(rel.startPython(pythonBin));
            const QJsonObject o = rel.exchange(QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("open")},
                {QStringLiteral("path"), QStringLiteral("relative/sample.db")},
                {QStringLiteral("readOnly"), true},
            });
            QVERIFY(!o.value(QStringLiteral("error")).toString().isEmpty());
            rel.finish();
        }

        // QUESAIL_SQLITE_ROOT containment rejection
        {
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("QUESAIL_SQLITE_ROOT"), allowedDir);
            WorkerProcess rootCheck;
            QVERIFY(rootCheck.startPython(pythonBin, env));
            const QJsonObject outside = rootCheck.exchange(QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("open")},
                {QStringLiteral("path"), outsideDb},
                {QStringLiteral("readOnly"), true},
            });
            QVERIFY(!outside.value(QStringLiteral("error")).toString().isEmpty());
            const QJsonObject inside = rootCheck.exchange(QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("open")},
                {QStringLiteral("path"), insideDb},
                {QStringLiteral("readOnly"), true},
            });
            QVERIFY2(inside.value(QStringLiteral("error")).toString().isEmpty(),
                     qPrintable(inside.value(QStringLiteral("error")).toString()));
            rootCheck.exchange(QJsonObject{{QStringLiteral("operation"), QStringLiteral("close")}});
            rootCheck.finish();
        }
    }

    void shellLaunchCommandFallback() {
        const QString shBin = QStandardPaths::findExecutable(QStringLiteral("sh"));
        const QString pythonBin = QStandardPaths::findExecutable(QStringLiteral("python3"));
        if (shBin.isEmpty() || pythonBin.isEmpty()) QSKIP("sh or python3 not found");
        if (!QStandardPaths::findExecutable(QStringLiteral("quesail-sqlite-worker")).isEmpty())
            QSKIP("quesail-sqlite-worker is installed on PATH; skipping fallback shell test");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("shell_test.db"));
        createEmptyFile(dbPath);

        const QByteArray cmd = quesail::sqlite_worker::buildRemoteLaunchCommand(QStringLiteral("nonexistentlegacy"));
        WorkerProcess worker;
        QVERIFY(worker.startShellCommand(shBin, cmd));
        const QJsonObject openResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("open")},
            {QStringLiteral("path"), dbPath},
            {QStringLiteral("readOnly"), true},
        });
        QVERIFY2(openResp.value(QStringLiteral("error")).toString().isEmpty(),
                 qPrintable(openResp.value(QStringLiteral("error")).toString()));
        QVERIFY(openResp.value(QStringLiteral("version")).toString().contains(QStringLiteral("(python3-fallback)")));
        const QJsonObject closeResp = worker.exchange(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("close")},
        });
        QVERIFY(closeResp.value(QStringLiteral("error")).toString().isEmpty());
        worker.finish();
    }
};

QTEST_MAIN(SqliteSshFallbackTest)
#include "sqlite_ssh_fallback_test.moc"
