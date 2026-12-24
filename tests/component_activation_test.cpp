// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "driver_release_resolver.hpp"
#include "quesail/component_manifest.hpp"
#include "quesail/driver_packages.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>
#include <cstring>

using namespace quesail;

namespace {

class MockNetworkReply final : public QNetworkReply {
public:
    MockNetworkReply(const QUrl &finalUrl,
                     int httpStatus,
                     QNetworkReply::NetworkError err,
                     const QString &errText,
                     const QByteArray &payload,
                     QObject *parent = nullptr)
        : QNetworkReply(parent), data_(payload) {
        setOperation(QNetworkAccessManager::GetOperation);
        setUrl(finalUrl);
        if (httpStatus > 0)
            setAttribute(QNetworkRequest::HttpStatusCodeAttribute, httpStatus);
        setError(err, errText);
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        setFinished(true);
        QTimer::singleShot(0, this, [this] {
            if (!data_.isEmpty())
                emit readyRead();
            emit finished();
        });
    }

    void abort() override {}

    qint64 bytesAvailable() const override {
        return qint64(data_.size()) - offset_ + QIODevice::bytesAvailable();
    }

protected:
    qint64 readData(char *out, qint64 maxSize) override {
        if (offset_ >= qint64(data_.size()))
            return -1;
        const qint64 n = qMin(maxSize, qint64(data_.size()) - offset_);
        std::memcpy(out, data_.constData() + offset_, size_t(n));
        offset_ += n;
        return n;
    }

private:
    QByteArray data_;
    qint64 offset_ = 0;
};

} // namespace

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

    void resolveDriverReleaseAssetFastFailAndProgressTests() {
        const ui::DriverMirrorSettings official;

        // 1. Transport timeout after redirect must fast-fail in 1 request and report redirected host.
        {
            ui::invalidateComponentManifestCache();
            QList<QUrl> requested;
            QStringList progressMessages;
            QString failedMessage;
            bool done = false;
            QObject ctx;
            DriverDownload base{QStringLiteral("Quesail-0.63.1-Worker-ServiceBus-macos-arm64.tar.gz"), {}, {}, 48 * 1024 * 1024, true};
            ui::resolveDriverReleaseAsset(
                &ctx,
                [&](const QUrl &url) -> QNetworkReply * {
                    requested.append(url);
                    return new MockNetworkReply(
                        QUrl(QStringLiteral("https://release-assets.githubusercontent.com/asset")),
                        0,
                        QNetworkReply::TimeoutError,
                        QStringLiteral("Operation timed out"),
                        QByteArray{},
                        &ctx);
                },
                [] { return false; },
                [] {},
                DriverPackage::ServiceBusWorker,
                base,
                official,
                [&](DriverDownload) { done = true; QFAIL("Unexpected success on timeout"); },
                [&](const QString &err) { failedMessage = err; done = true; },
                [&](const QString &msg) { progressMessages.append(msg); },
                QStringLiteral("0.63.1"));
            QTRY_VERIFY_WITH_TIMEOUT(done, 3000);
            QCOMPARE(int(requested.size()), 1);
            QVERIFY(!progressMessages.isEmpty());
            QVERIFY(progressMessages.first().contains(QStringLiteral("正在读取组件清单")));
            QVERIFY(failedMessage.contains(QStringLiteral("release-assets.githubusercontent.com")));
            QVERIFY(failedMessage.contains(QStringLiteral("超时")));
        }

        // 2. -dev builds must short-circuit without querying nonexistent vX.Y.Z-dev tags.
        {
            ui::invalidateComponentManifestCache();
            int calls = 0;
            QString failedMessage;
            bool done = false;
            QObject ctx;
            DriverDownload javaBase{QStringLiteral("Quesail-0.64.0-Java-macos-arm64.tar.gz"), {}, {}, 128 * 1024 * 1024, true};
            ui::resolveDriverReleaseAsset(
                &ctx,
                [&](const QUrl &url) -> QNetworkReply * {
                    ++calls;
                    return new MockNetworkReply(url, 404, QNetworkReply::ContentNotFoundError, QStringLiteral("404"), {}, &ctx);
                },
                [] { return false; },
                [] {},
                DriverPackage::Java,
                javaBase,
                official,
                [&](DriverDownload) { done = true; QFAIL("Unexpected resolve on -dev Java"); },
                [&](const QString &err) { failedMessage = err; done = true; },
                {},
                QStringLiteral("0.64.0-dev"));
            QVERIFY(done);
            QCOMPARE(calls, 0);
            QVERIFY(!failedMessage.isEmpty());

            // Worker on -dev queries manifest once, skips v0.64.0-dev sidecar/sums/API on 404.
            calls = 0;
            failedMessage.clear();
            done = false;
            DriverDownload workerBase{QStringLiteral("Quesail-0.64.0-Worker-ServiceBus-macos-arm64.tar.gz"), {}, {}, 48 * 1024 * 1024, true};
            ui::resolveDriverReleaseAsset(
                &ctx,
                [&](const QUrl &url) -> QNetworkReply * {
                    ++calls;
                    return new MockNetworkReply(url, 404, QNetworkReply::ContentNotFoundError, QStringLiteral("404"), {}, &ctx);
                },
                [] { return false; },
                [] {},
                DriverPackage::ServiceBusWorker,
                workerBase,
                official,
                [&](DriverDownload) { done = true; QFAIL("Unexpected resolve on -dev worker 404"); },
                [&](const QString &err) { failedMessage = err; done = true; },
                {},
                QStringLiteral("0.64.0-dev"));
            QTRY_VERIFY_WITH_TIMEOUT(done, 3000);
            QCOMPARE(calls, 1);
            QVERIFY(!failedMessage.isEmpty());
        }

        // 3. Stable version falls back from HTTP 404 sidecar to SHA256SUMS.txt with progress updates.
        {
            ui::invalidateComponentManifestCache();
            const QString assetName = QStringLiteral("Quesail-0.63.1-Java-macos-arm64.tar.gz");
            const QString shaHex = QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
            QList<QUrl> requested;
            QStringList progressMessages;
            DriverDownload resolved;
            bool done = false;
            QObject ctx;
            DriverDownload javaBase{assetName, {}, {}, 128 * 1024 * 1024, true};
            ui::resolveDriverReleaseAsset(
                &ctx,
                [&](const QUrl &url) -> QNetworkReply * {
                    requested.append(url);
                    if (int(requested.size()) == 1) {
                        return new MockNetworkReply(url, 404, QNetworkReply::ContentNotFoundError, QStringLiteral("Not Found"), {}, &ctx);
                    }
                    const QByteArray sums = (shaHex + QStringLiteral("  ") + assetName + QLatin1Char('\n')).toUtf8();
                    return new MockNetworkReply(url, 200, QNetworkReply::NoError, QString{}, sums, &ctx);
                },
                [] { return false; },
                [] {},
                DriverPackage::Java,
                javaBase,
                official,
                [&](DriverDownload dl) { resolved = std::move(dl); done = true; },
                [&](const QString &err) { done = true; QFAIL(qPrintable(err)); },
                [&](const QString &msg) { progressMessages.append(msg); },
                QStringLiteral("0.63.1"));
            QTRY_VERIFY_WITH_TIMEOUT(done, 3000);
            QCOMPARE(int(requested.size()), 2);
            QCOMPARE(int(progressMessages.size()), 2);
            QCOMPARE(resolved.url, QUrl(QStringLiteral("https://github.com/duhbbx/Quesail/releases/download/v0.63.1/") + assetName));
            QCOMPARE(QString::fromLatin1(resolved.sha256.toHex()).toLower(), shaHex);
        }
    }
};

QTEST_MAIN(ComponentActivationTest)
#include "component_activation_test.moc"
