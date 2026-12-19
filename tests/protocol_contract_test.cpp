#include "quesail/agent_desktop.hpp"
#include "quesail/worker_protocol.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <QtTest>

namespace {

QJsonObject loadFixture(const QString &name) {
    QFile file(QStringLiteral(QUESAIL_SOURCE_DIR) + QStringLiteral("/tests/fixtures/contracts/") + name);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

} // namespace

class ProtocolContractTest final : public QObject {
    Q_OBJECT

private slots:
    void workerRpcFrameAndResponseContracts() {
        const auto fixture = loadFixture(QStringLiteral("worker_rpc_contracts.json"));
        QVERIFY(!fixture.isEmpty());
        QCOMPARE(fixture.value(QStringLiteral("version")).toInt(), 1);

        const auto requests = fixture.value(QStringLiteral("sample_requests")).toArray();
        QVERIFY(!requests.isEmpty());
        for (const auto &entry : requests) {
            const QByteArray payload = QJsonDocument(entry.toObject()).toJson(QJsonDocument::Compact);
            QString err;
            QByteArray frame = quesail::encodeWorkerRpcFrame(payload, &err);
            QVERIFY2(!frame.isEmpty(), qPrintable(err));

            QByteArray decoded;
            QCOMPARE(quesail::tryDecodeWorkerRpcFrame(frame, decoded, &err), quesail::WorkerFrameDecodeStatus::Ok);
            QCOMPARE(decoded, payload);
            QVERIFY(frame.isEmpty());
        }

        // Malformed oversized length prefix must fail safely
        QByteArray badFrame(8, '\0');
        qToBigEndian<quint32>(quesail::kMaxWorkerRpcFrameBytes + 1u, reinterpret_cast<uchar *>(badFrame.data()));
        QByteArray out;
        QString err;
        QCOMPARE(quesail::tryDecodeWorkerRpcFrame(badFrame, out, &err), quesail::WorkerFrameDecodeStatus::Invalid);

        // Success & error envelope round-trip
        QByteArray okFrame = quesail::encodeWorkerRpcSuccessFrame(QStringLiteral("c1"), QJsonObject{{QStringLiteral("ok"), true}});
        QCOMPARE(quesail::tryDecodeWorkerRpcFrame(okFrame, out, &err), quesail::WorkerFrameDecodeStatus::Ok);
        const auto okObj = QJsonDocument::fromJson(out).object();
        QCOMPARE(okObj.value(QStringLiteral("jsonrpc")).toString(), QStringLiteral("2.0"));
        QCOMPARE(okObj.value(QStringLiteral("id")).toString(), QStringLiteral("c1"));
        QCOMPARE(okObj.value(QStringLiteral("result")).toObject().value(QStringLiteral("ok")).toBool(), true);

        QByteArray errFrame = quesail::encodeWorkerRpcErrorFrame(
            QStringLiteral("c2"),
            static_cast<int>(quesail::WorkerRpcErrorCode::InvalidParams),
            QStringLiteral("bad params"));
        QCOMPARE(quesail::tryDecodeWorkerRpcFrame(errFrame, out, &err), quesail::WorkerFrameDecodeStatus::Ok);
        const auto errObj = QJsonDocument::fromJson(out).object();
        QCOMPARE(errObj.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
                 static_cast<int>(quesail::WorkerRpcErrorCode::InvalidParams));
    }

    void workerProfileContractToleratesUnknownFields() {
        const auto fixture = loadFixture(QStringLiteral("worker_rpc_contracts.json"));
        const auto profileObj = fixture.value(QStringLiteral("profile_sample")).toObject();
        quesail::ConnectionProfile profile;
        QString err;
        QVERIFY2(quesail::parseWorkerConnectionProfile(profileObj, QString(), profile, &err), qPrintable(err));
        QCOMPARE(profile.id, QStringLiteral("conn-contract-1"));
        QCOMPARE(profile.driver, quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(profile.database, QStringLiteral("contract_db"));
        QVERIFY(profile.readOnly);

        const auto aliases = fixture.value(QStringLiteral("driver_aliases")).toObject();
        for (auto it = aliases.begin(); it != aliases.end(); ++it) {
            QVERIFY(quesail::parseWorkerDriverKind(it.key()) != quesail::DatabaseKind::Unknown);
        }
    }

    void agentIpcToolContracts() {
        const auto fixture = loadFixture(QStringLiteral("agent_ipc_contracts.json"));
        QVERIFY(!fixture.isEmpty());
        const auto tools = fixture.value(QStringLiteral("tools")).toArray();
        QVERIFY(!tools.isEmpty());

        const auto exported = quesail::agentConnectionTools();
        QSet<QString> exportedNames;
        for (const auto &v : exported)
            exportedNames.insert(v.toObject().value(QStringLiteral("name")).toString());

        for (const auto &item : tools) {
            const auto obj = item.toObject();
            const QString name = obj.value(QStringLiteral("name")).toString();
            QVERIFY2(exportedNames.contains(name), qPrintable(name));
            QVERIFY(quesail::agentConnectionToolPermission(name) != quesail::AgentPermission::Disabled);
            QVERIFY2(quesail::validAgentConnectionArguments(name, obj.value(QStringLiteral("valid_args")).toObject()),
                     qPrintable(name));
            QVERIFY2(!quesail::validAgentConnectionArguments(name, obj.value(QStringLiteral("invalid_args")).toObject()),
                     qPrintable(name));
        }
    }
};

QTEST_MAIN(ProtocolContractTest)
#include "protocol_contract_test.moc"
