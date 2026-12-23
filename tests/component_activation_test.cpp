// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "driver_release_resolver.hpp"
#include "quesail/component_manifest.hpp"
#include "quesail/driver_packages.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace quesail;

class ComponentActivationTest final : public QObject {
    Q_OBJECT

private slots:
    void localComponentActivationAndProtocolGuardTests() {
        const QString platform = packagePlatform();
        if (platform.isEmpty() || platform == QStringLiteral("windows7-x86_64"))
            QSKIP("No worker platform for this target");

        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString exeName = workerExecutableName(DriverPackage::ServiceBusWorker);
        const QString targetDir = root.filePath(QStringLiteral("installed/servicebus-worker/p1"));

        auto writeMockPayload = [&](const QString &dirPath, int protoVer, const QString &workerId, const QString &version) {
            QVERIFY(QDir().mkpath(dirPath));
            const QString exePath = QDir(dirPath).filePath(exeName);
            QFile exe(exePath);
            QVERIFY(exe.open(QIODevice::WriteOnly));
            exe.write(QStringLiteral("#!/bin/sh\necho '{\"worker\":\"%1\",\"protocolVersion\":%2,\"workerVersion\":\"%3\"}'\n")
                          .arg(workerId).arg(protoVer).arg(version).toUtf8());
            exe.close();
            QVERIFY(QFile::setPermissions(exePath,
                QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                QFile::ReadGroup | QFile::ExeGroup));
            WorkerManifest m;
            m.packageKey = QStringLiteral("servicebus-worker");
            m.platform = platform;
            m.protocolVersion = protoVer;
            m.workerVersion = version;
            m.valid = true;
            QVERIFY(writeWorkerManifest(dirPath, m));
        };

        const QString goodPayload = root.filePath(QStringLiteral("payload-good"));
        writeMockPayload(goodPayload, 1, QStringLiteral("servicebus"), QStringLiteral("1.2.3"));
        const QString expectedSha = QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
        auto okOutcome = ui::activateExtractedComponentDir(
            DriverPackage::ServiceBusWorker, goodPayload, targetDir, exeName, expectedSha, 1, nullptr);
        QVERIFY2(okOutcome.ok, qPrintable(okOutcome.message));
        const auto installed = readWorkerManifest(targetDir);
        QVERIFY(installed.valid);
        QCOMPARE(installed.workerVersion, QStringLiteral("1.2.3"));
        QCOMPARE(installed.sha256, expectedSha);

        // Incompatible protocol version must fail BEFORE overwriting existing install.
        const QString badProtoPayload = root.filePath(QStringLiteral("payload-bad-proto"));
        writeMockPayload(badProtoPayload, 99, QStringLiteral("servicebus"), QStringLiteral("9.0.0"));
        const QString badOutcomeSha = QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
        auto badOutcome = ui::activateExtractedComponentDir(
            DriverPackage::ServiceBusWorker, badProtoPayload, targetDir, exeName, badOutcomeSha, 2, nullptr);
        QVERIFY(!badOutcome.ok);
        QVERIFY(badOutcome.message.contains(QStringLiteral("v99")));

        // Existing valid installation must remain untouched.
        const auto stillInstalled = readWorkerManifest(targetDir);
        QCOMPARE(stillInstalled.workerVersion, QStringLiteral("1.2.3"));
        QCOMPARE(stillInstalled.sha256, expectedSha);

        // Wrong worker ID must be rejected.
        const QString wrongWorkerPayload = root.filePath(QStringLiteral("payload-wrong-worker"));
        writeMockPayload(wrongWorkerPayload, 1, QStringLiteral("mongo"), QStringLiteral("1.0.0"));
        auto wrongOutcome = ui::activateExtractedComponentDir(
            DriverPackage::ServiceBusWorker, wrongWorkerPayload, targetDir, exeName, badOutcomeSha, 3, nullptr);
        QVERIFY(!wrongOutcome.ok);
        QCOMPARE(readWorkerManifest(targetDir).workerVersion, QStringLiteral("1.2.3"));

        QCOMPARE(activeWorkerProcessCount(DriverPackage::ServiceBusWorker), 0);
    }
};

QTEST_MAIN(ComponentActivationTest)
#include "component_activation_test.moc"
