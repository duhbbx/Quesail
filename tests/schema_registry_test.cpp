// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/schema_registry.hpp"
#include "schema_registry_pane.hpp"

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QStringList>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QtTest>

#include <memory>

namespace {

class MockSchemaRegistryServer : public QObject {
public:
    bool fallbackConfigToSubjects = false;
    QString lastMethod;
    QString lastPath;
    QString lastAuthHeader;
    QByteArray lastBody;
    QStringList subjects = QStringList{QStringLiteral("orders-value"), QStringLiteral("users-value")};
    QVector<int> deletedVersions;
    int nextSchemaId = 42;

    bool start(quint16 &portOut) {
        server_.setMaxPendingConnections(16);
        connect(&server_, &QTcpServer::newConnection, this, &MockSchemaRegistryServer::acceptClients);
        if (!server_.listen(QHostAddress::LocalHost, 0))
            return false;
        portOut = server_.serverPort();
        return true;
    }

private:
    void acceptClients() {
        while (QTcpSocket *socket = server_.nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer]() {
                buffer->append(socket->readAll());
                const int headerEnd = buffer->indexOf("\r\n\r\n");
                if (headerEnd < 0)
                    return;

                const QByteArray headerPart = buffer->left(headerEnd);
                const QList<QByteArray> lines = headerPart.split('\n');
                if (lines.isEmpty())
                    return;

                int contentLength = 0;
                QString authHeader;
                for (int i = 1; i < int(lines.size()); ++i) {
                    const QByteArray line = lines.at(i).trimmed();
                    const int colon = line.indexOf(':');
                    if (colon <= 0)
                        continue;
                    const QByteArray key = line.left(colon).trimmed().toLower();
                    const QByteArray val = line.mid(colon + 1).trimmed();
                    if (key == "content-length")
                        contentLength = val.toInt();
                    else if (key == "authorization")
                        authHeader = QString::fromLatin1(val);
                }

                const int totalNeeded = headerEnd + 4 + contentLength;
                if (int(buffer->size()) < totalNeeded)
                    return;

                const QList<QByteArray> reqLine = lines.at(0).trimmed().split(' ');
                const QString method = reqLine.size() > 0 ? QString::fromLatin1(reqLine.at(0)) : QString();
                const QString rawTarget = reqLine.size() > 1 ? QString::fromLatin1(reqLine.at(1)) : QString();
                const int qPos = rawTarget.indexOf(QLatin1Char('?'));
                const QString path = qPos >= 0 ? rawTarget.left(qPos) : rawTarget;
                const QByteArray body = buffer->mid(headerEnd + 4, contentLength);

                lastMethod = method;
                lastPath = path;
                lastAuthHeader = authHeader;
                lastBody = body;

                int status = 404;
                QByteArray respBody = "{\"error_code\":40401,\"message\":\"Not found\"}";

                if (method == QLatin1String("GET") && path == QLatin1String("/config")) {
                    if (fallbackConfigToSubjects) {
                        status = 404;
                        respBody = "{\"error_code\":404,\"message\":\"disabled\"}";
                    } else {
                        status = 200;
                        respBody = "{\"compatibilityLevel\":\"BACKWARD\"}";
                    }
                } else if (method == QLatin1String("GET") && path == QLatin1String("/config/orders-value")) {
                    status = 200;
                    respBody = "{\"compatibilityLevel\":\"FULL\"}";
                } else if (method == QLatin1String("GET") && path == QLatin1String("/config/users-value")) {
                    status = 404;
                    respBody = "{\"error_code\":40408,\"message\":\"Subject level not set\"}";
                } else if (method == QLatin1String("GET") && path == QLatin1String("/subjects")) {
                    QJsonArray arr;
                    for (int i = 0; i < int(subjects.size()); ++i)
                        arr.append(subjects.at(i));
                    status = 200;
                    respBody = QJsonDocument(arr).toJson(QJsonDocument::Compact);
                } else if (method == QLatin1String("GET") && path == QLatin1String("/subjects/orders-value/versions")) {
                    status = 200;
                    respBody = "[1,2]";
                } else if (method == QLatin1String("GET") &&
                           (path == QLatin1String("/subjects/orders-value/versions/latest") ||
                            path == QLatin1String("/subjects/orders-value/versions/2"))) {
                    QJsonObject obj;
                    obj.insert(QStringLiteral("subject"), QStringLiteral("orders-value"));
                    obj.insert(QStringLiteral("version"), 2);
                    obj.insert(QStringLiteral("id"), 102);
                    obj.insert(QStringLiteral("schemaType"), QStringLiteral("AVRO"));
                    obj.insert(QStringLiteral("schema"),
                               QStringLiteral("{\"type\":\"record\",\"name\":\"Order\",\"fields\":[{\"name\":\"id\",\"type\":\"long\"},{\"name\":\"total\",\"type\":\"double\"}]}"));
                    status = 200;
                    respBody = QJsonDocument(obj).toJson(QJsonDocument::Compact);
                } else if (method == QLatin1String("GET") && path == QLatin1String("/subjects/orders-value/versions/1")) {
                    QJsonObject obj;
                    obj.insert(QStringLiteral("subject"), QStringLiteral("orders-value"));
                    obj.insert(QStringLiteral("version"), 1);
                    obj.insert(QStringLiteral("id"), 101);
                    obj.insert(QStringLiteral("schema"),
                               QStringLiteral("{\"type\":\"record\",\"name\":\"Order\",\"fields\":[{\"name\":\"id\",\"type\":\"long\"}]}"));
                    status = 200;
                    respBody = QJsonDocument(obj).toJson(QJsonDocument::Compact);
                } else if (method == QLatin1String("POST") &&
                           path == QLatin1String("/compatibility/subjects/orders-value/versions/latest")) {
                    QJsonObject obj;
                    const bool compatible = body.contains("total");
                    obj.insert(QStringLiteral("is_compatible"), compatible);
                    if (!compatible) {
                        QJsonArray msgs;
                        msgs.append(QStringLiteral("READER_FIELD_MISSING_DEFAULT_VALUE"));
                        obj.insert(QStringLiteral("messages"), msgs);
                    }
                    status = 200;
                    respBody = QJsonDocument(obj).toJson(QJsonDocument::Compact);
                } else if (method == QLatin1String("POST") &&
                           path == QLatin1String("/subjects/orders-value/versions")) {
                    QJsonObject obj;
                    obj.insert(QStringLiteral("id"), nextSchemaId++);
                    status = 200;
                    respBody = QJsonDocument(obj).toJson(QJsonDocument::Compact);
                } else if (method == QLatin1String("DELETE") &&
                           path == QLatin1String("/subjects/orders-value/versions/1")) {
                    deletedVersions.append(1);
                    status = 200;
                    respBody = "1";
                }

                const QByteArray statusText = status == 200 ? "OK" : "Not Found";
                QByteArray httpResp;
                httpResp += "HTTP/1.1 " + QByteArray::number(status) + " " + statusText + "\r\n";
                httpResp += "Content-Type: application/vnd.schemaregistry.v1+json\r\n";
                httpResp += "Content-Length: " + QByteArray::number(int(respBody.size())) + "\r\n";
                httpResp += "Connection: close\r\n\r\n";
                httpResp += respBody;
                socket->write(httpResp);
                socket->flush();
                socket->disconnectFromHost();
                socket->deleteLater();
            });
        }
    }

    QTcpServer server_;
};

quesail::ConnectionProfile makeMockProfile(quint16 port) {
    quesail::ConnectionProfile p;
    p.id = QStringLiteral("sr-test");
    p.name = QStringLiteral("Mock SR");
    p.driver = quesail::DatabaseKind::SchemaRegistry;
    p.host = QStringLiteral("127.0.0.1");
    p.port = int(port);
    p.tls = false;
    return p;
}

struct ScopedMockServer {
    QThread thread;
    MockSchemaRegistryServer *mock = nullptr;
    quint16 port = 0;

    bool start() {
        mock = new MockSchemaRegistryServer();
        mock->moveToThread(&thread);
        thread.start();
        bool started = false;
        QMetaObject::invokeMethod(
            mock,
            [this, &started]() { started = mock->start(port); },
            Qt::BlockingQueuedConnection);
        return started && port > 0;
    }

    ~ScopedMockServer() {
        if (thread.isRunning()) {
            if (mock) {
                QMetaObject::invokeMethod(
                    mock,
                    [this]() {
                        delete mock;
                        mock = nullptr;
                    },
                    Qt::BlockingQueuedConnection);
            }
            thread.quit();
            thread.wait();
        } else {
            delete mock;
            mock = nullptr;
        }
    }
};

} // namespace

class SchemaRegistryTest : public QObject {
    Q_OBJECT

private slots:
    void testBaseUrlBuilder() {
        quesail::ConnectionProfile p;
        p.host = QStringLiteral("registry.local");
        p.port = 8081;
        p.tls = false;
        QCOMPARE(quesail::buildSchemaRegistryBaseUrl(p), QStringLiteral("http://registry.local:8081"));

        p.tls = true;
        p.port = 443;
        p.database = QStringLiteral("/apis/ccompat/v7/");
        QCOMPARE(quesail::buildSchemaRegistryBaseUrl(p),
                 QStringLiteral("https://registry.local/apis/ccompat/v7"));

        p.host = QStringLiteral("https://sr.example.com:8443/prefix/");
        QCOMPARE(quesail::buildSchemaRegistryBaseUrl(p),
                 QStringLiteral("https://sr.example.com:8443/prefix"));
    }

    void testPrettyFormatSchemaText() {
        const QString avro = QStringLiteral("{\"type\":\"record\",\"name\":\"User\",\"fields\":[]}");
        const QString formattedAvro = quesail::prettyFormatSchemaText(QStringLiteral("AVRO"), avro);
        QVERIFY(formattedAvro.contains(QLatin1Char('\n')));
        QVERIFY(formattedAvro.contains(QStringLiteral("\"name\": \"User\"")));

        const QString proto = QStringLiteral("syntax = \"proto3\";   \r\nmessage Order {\r\n  int64 id = 1;  \r\n}");
        const QString formattedProto = quesail::prettyFormatSchemaText(QStringLiteral("PROTOBUF"), proto);
        QCOMPARE(formattedProto, QStringLiteral("syntax = \"proto3\";\nmessage Order {\n  int64 id = 1;\n}"));
    }

    void testComputeSchemaLineDiff() {
        QVERIFY(quesail::computeSchemaLineDiff({}, {}).isEmpty());

        const auto identical = quesail::computeSchemaLineDiff(QStringLiteral("a\nb"), QStringLiteral("a\nb"));
        QCOMPARE(int(identical.size()), 2);
        QCOMPARE(identical.at(0).kind, quesail::SchemaDiffLineKind::Context);
        QCOMPARE(identical.at(1).kind, quesail::SchemaDiffLineKind::Context);

        const auto mixed = quesail::computeSchemaLineDiff(
            QStringLiteral("line1\noldLine\nline3"),
            QStringLiteral("line1\nnewLine\nline3\naddedLine"));
        int added = 0;
        int removed = 0;
        int context = 0;
        for (int i = 0; i < int(mixed.size()); ++i) {
            if (mixed.at(i).kind == quesail::SchemaDiffLineKind::Added)
                ++added;
            else if (mixed.at(i).kind == quesail::SchemaDiffLineKind::Removed)
                ++removed;
            else
                ++context;
        }
        QCOMPARE(context, 2);
        QCOMPARE(removed, 1);
        QCOMPARE(added, 2);
    }

    void testJsonParsers() {
        const QByteArray verJson =
            QByteArrayLiteral("{\"subject\":\"orders-value\",\"version\":3,\"id\":77,\"schema\":\"{\\\"type\\\":\\\"string\\\"}\"}");
        const auto rec = quesail::parseSchemaVersionJson(verJson);
        QCOMPARE(rec.subject, QStringLiteral("orders-value"));
        QCOMPARE(rec.version, 3);
        QCOMPARE(rec.schemaId, 77);
        QCOMPARE(rec.schemaType, QStringLiteral("AVRO"));
        QCOMPARE(rec.schemaText, QStringLiteral("{\"type\":\"string\"}"));

        const auto compatOk = quesail::parseCompatibilityJson(QByteArrayLiteral("{\"is_compatible\":true}"));
        QVERIFY(compatOk.ok);
        QVERIFY(compatOk.compatible);

        const auto compatFail = quesail::parseCompatibilityJson(
            QByteArrayLiteral("{\"is_compatible\":false,\"messages\":[\"INCOMPATIBLE_TYPE\"]}"));
        QVERIFY(compatFail.ok);
        QVERIFY(!compatFail.compatible);
        QCOMPARE(compatFail.messages, QStringList{QStringLiteral("INCOMPATIBLE_TYPE")});

        const auto compatInvalid = quesail::parseCompatibilityJson(QByteArrayLiteral("{\"error_code\":500,\"message\":\"boom\"}"));
        QVERIFY(!compatInvalid.ok);
        QCOMPARE(compatInvalid.error, QStringLiteral("boom"));
    }

    void testAllRestOperationsAgainstMockServer() {
        ScopedMockServer srv;
        QVERIFY(srv.start());

        const quesail::ConnectionProfile profile = makeMockProfile(srv.port);

        // 1. testSchemaRegistryConnection (/config)
        QString info;
        QString err;
        QVERIFY2(quesail::testSchemaRegistryConnection(profile, &info, &err, 3000), qPrintable(err));
        QVERIFY(info.contains(QStringLiteral("BACKWARD")));

        // 1b. fallback to /subjects
        QMetaObject::invokeMethod(
            srv.mock,
            [&]() { srv.mock->fallbackConfigToSubjects = true; },
            Qt::BlockingQueuedConnection);
        info.clear();
        err.clear();
        QVERIFY2(quesail::testSchemaRegistryConnection(profile, &info, &err, 3000), qPrintable(err));
        QVERIFY(info.contains(QStringLiteral("2")));
        QMetaObject::invokeMethod(
            srv.mock,
            [&]() { srv.mock->fallbackConfigToSubjects = false; },
            Qt::BlockingQueuedConnection);

        // 2. listSchemaSubjects
        const QStringList subjects = quesail::listSchemaSubjects(profile, &err);
        QCOMPARE(subjects, (QStringList{QStringLiteral("orders-value"), QStringLiteral("users-value")}));

        // 3. listSubjectVersions
        const QVector<int> versions = quesail::listSubjectVersions(profile, QStringLiteral("orders-value"), &err);
        QCOMPARE(versions, (QVector<int>{1, 2}));

        // 4. fetchSchemaVersion (latest when version <= 0)
        const auto latestRec = quesail::fetchSchemaVersion(profile, QStringLiteral("orders-value"), 0, &err);
        QCOMPARE(latestRec.version, 2);
        QCOMPARE(latestRec.schemaId, 102);
        QVERIFY(latestRec.schemaText.contains(QStringLiteral("total")));

        // 5. fetchSubjectCompatibilityLevel (subject-specific and fallback)
        QCOMPARE(quesail::fetchSubjectCompatibilityLevel(profile, QStringLiteral("orders-value"), &err),
                 QStringLiteral("FULL"));
        QCOMPARE(quesail::fetchSubjectCompatibilityLevel(profile, QStringLiteral("users-value"), &err),
                 QStringLiteral("BACKWARD"));

        // 6. checkSchemaCompatibility (pass & fail)
        const auto okCompat = quesail::checkSchemaCompatibility(
            profile, QStringLiteral("orders-value"), QStringLiteral("AVRO"),
            QStringLiteral("{\"type\":\"record\",\"name\":\"Order\",\"fields\":[{\"name\":\"total\",\"type\":\"double\"}]}"));
        QVERIFY(okCompat.ok);
        QVERIFY(okCompat.compatible);

        const auto failCompat = quesail::checkSchemaCompatibility(
            profile, QStringLiteral("orders-value"), QStringLiteral("AVRO"),
            QStringLiteral("{\"type\":\"record\",\"name\":\"Order\",\"fields\":[]}"));
        QVERIFY(failCompat.ok);
        QVERIFY(!failCompat.compatible);
        QCOMPARE(failCompat.messages, QStringList{QStringLiteral("READER_FIELD_MISSING_DEFAULT_VALUE")});

        // 7. registerSchemaVersion (also verifies Basic auth header in memory)
        quesail::ConnectionProfile authProfile = profile;
        authProfile.user = QStringLiteral("alice");
        authProfile.password = QStringLiteral("secret-token");
        const auto regRes = quesail::registerSchemaVersion(
            authProfile, QStringLiteral("orders-value"), QStringLiteral("AVRO"),
            QStringLiteral("{\"type\":\"string\"}"));
        QVERIFY(regRes.ok);
        QCOMPARE(regRes.schemaId, 42);
        QString seenAuth;
        QMetaObject::invokeMethod(
            srv.mock,
            [&]() { seenAuth = srv.mock->lastAuthHeader; },
            Qt::BlockingQueuedConnection);
        QVERIFY(seenAuth.startsWith(QStringLiteral("Basic ")));

        // 8. deleteSubjectVersion
        const auto delRes = quesail::deleteSubjectVersion(profile, QStringLiteral("orders-value"), 1);
        QVERIFY(delRes.ok);
    }

    void testSchemaRegistryPaneSmoke() {
        ScopedMockServer srv;
        QVERIFY(srv.start());

        SchemaRegistryPane pane(makeMockProfile(srv.port));
        pane.show();
        pane.refreshSubjects();

        auto *subjectTable = pane.findChild<QTableWidget *>(QStringLiteral("schemaRegistrySubjectTable"));
        QVERIFY(subjectTable != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(subjectTable->rowCount(), 2, 5000);

        subjectTable->setCurrentCell(0, 0);
        auto *editor = pane.findChild<QPlainTextEdit *>(QStringLiteral("schemaRegistryEditor"));
        QVERIFY(editor != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(editor->toPlainText().contains(QStringLiteral("Order")), 5000);

        const QJsonObject state = pane.sessionState();
        QCOMPARE(state.value(QStringLiteral("subject")).toString(), QStringLiteral("orders-value"));
    }
};

QTEST_MAIN(SchemaRegistryTest)
#include "schema_registry_test.moc"
