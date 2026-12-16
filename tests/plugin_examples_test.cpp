#include "quesail/plugin_sdk.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

namespace {

bool isQuesailSourceRoot(const QDir &dir) {
    return dir.exists(QStringLiteral("CMakeLists.txt")) &&
           dir.exists(QStringLiteral("plugins/examples/markdown-dictionary-export/manifest.json")) &&
           dir.exists(QStringLiteral("plugins/examples/custom-masking-tool/manifest.json"));
}

QString resolveSourceRoot() {
#ifdef QUESAIL_SOURCE_DIR
    const QDir configured(QString::fromUtf8(QUESAIL_SOURCE_DIR));
    if (isQuesailSourceRoot(configured))
        return configured.absolutePath();
#endif

    const QFileInfo selfInfo(QString::fromUtf8(__FILE__));
    if (selfInfo.exists()) {
        QDir fromFile = selfInfo.absoluteDir();
        if (fromFile.cdUp() && isQuesailSourceRoot(fromFile))
            return fromFile.absolutePath();
    }

    const QStringList startPoints{
        QDir::currentPath(),
        QCoreApplication::applicationDirPath(),
    };
    for (const QString &start : startPoints) {
        QDir probe(start);
        for (int depth = 0; depth < 6; ++depth) {
            if (isQuesailSourceRoot(probe))
                return probe.absolutePath();
            if (!probe.cdUp())
                break;
        }
    }
    return {};
}

bool writeFileBytes(const QString &path, const QByteArray &bytes) {
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(bytes) == bytes.size();
}

QByteArray readFileBytes(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

QString sha256Hex(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()).toLower();
}

bool copyDirectoryRecursively(const QString &srcDir, const QString &dstDir) {
    const QDir source(srcDir);
    if (!source.exists())
        return false;
    if (!QDir().mkpath(dstDir))
        return false;
    const QFileInfoList entries = source.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries);
    for (const QFileInfo &entry : entries) {
        const QString srcPath = entry.absoluteFilePath();
        const QString dstPath = QDir(dstDir).filePath(entry.fileName());
        if (entry.isDir()) {
            if (!copyDirectoryRecursively(srcPath, dstPath))
                return false;
        } else {
            QFile::remove(dstPath);
            if (!QFile::copy(srcPath, dstPath))
                return false;
            QFile::setPermissions(dstPath, entry.permissions());
        }
    }
    return true;
}

} // namespace

class PluginExamplesTest : public QObject {
    Q_OBJECT

private:
    QString sourceRoot_;

private slots:
    void initTestCase() {
        sourceRoot_ = resolveSourceRoot();
        QVERIFY2(!sourceRoot_.isEmpty(), "Could not locate Quesail source root containing plugins/examples");
    }

    void exampleManifestsValidateAndRoundTripThroughRegistry() {
        const QString mdDir = QDir(sourceRoot_).filePath(QStringLiteral("plugins/examples/markdown-dictionary-export"));
        const QString maskDir = QDir(sourceRoot_).filePath(QStringLiteral("plugins/examples/custom-masking-tool"));

        const quesail::PluginVerificationResult mdRes = quesail::verifyPluginPackage(mdDir, false);
        QVERIFY2(mdRes.valid, qPrintable(mdRes.error));
        QVERIFY(mdRes.manifestOk);
        QVERIFY(mdRes.apiCompatible);
        QVERIFY(mdRes.executablePresent);
        QVERIFY(mdRes.sha256Matched);

        const quesail::PluginVerificationResult maskRes = quesail::verifyPluginPackage(maskDir, false);
        QVERIFY2(maskRes.valid, qPrintable(maskRes.error));
        QVERIFY(maskRes.manifestOk);
        QVERIFY(maskRes.apiCompatible);
        QVERIFY(maskRes.executablePresent);
        QVERIFY(maskRes.sha256Matched);

        QString err;
        const quesail::PluginManifest mdManifest =
            quesail::parsePluginManifest(readFileBytes(QDir(mdDir).filePath(QStringLiteral("manifest.json"))), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(mdManifest.id, QStringLiteral("com.quesail.example.markdown-dictionary-export"));
        QCOMPARE(mdManifest.extensionPoints, QVector<quesail::PluginExtensionPoint>{quesail::PluginExtensionPoint::ExportFormat});

        const quesail::PluginManifest maskManifest =
            quesail::parsePluginManifest(readFileBytes(QDir(maskDir).filePath(QStringLiteral("manifest.json"))), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(maskManifest.id, QStringLiteral("com.quesail.example.custom-masking-tool"));
        QCOMPARE(maskManifest.extensionPoints,
                 (QVector<quesail::PluginExtensionPoint>{quesail::PluginExtensionPoint::WorkspaceTool,
                                                         quesail::PluginExtensionPoint::AiTool}));

        // Verify template manifest parses cleanly
        const QString tmplPath = QDir(sourceRoot_).filePath(QStringLiteral("plugins/examples/plugin-template/manifest.json.tmpl"));
        const quesail::PluginManifest tmplManifest = quesail::parsePluginManifest(readFileBytes(tmplPath), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(tmplManifest.apiVersion, quesail::pluginHostApiVersion);

        // Registry save/load round-trip
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString registryPath = temp.filePath(QStringLiteral("registry/plugins.json"));
        const QVector<quesail::PluginManifest> installed{mdManifest, maskManifest};
        QVERIFY2(quesail::saveInstalledPlugins(registryPath, installed, &err), qPrintable(err));

        QVector<quesail::PluginManifest> reloaded;
        QVERIFY2(quesail::loadInstalledPlugins(registryPath, reloaded, &err), qPrintable(err));
        QCOMPARE(reloaded, installed);
    }

    void sha256AndEd25519TamperDetection() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const QString srcMdDir = QDir(sourceRoot_).filePath(QStringLiteral("plugins/examples/markdown-dictionary-export"));
        const QString pkgDir = temp.filePath(QStringLiteral("md-signed"));
        QVERIFY(copyDirectoryRecursively(srcMdDir, pkgDir));

        const QString manifestPath = QDir(pkgDir).filePath(QStringLiteral("manifest.json"));
        QString err;
        quesail::PluginManifest manifest = quesail::parsePluginManifest(readFileBytes(manifestPath), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        const QString exePath = QDir(pkgDir).filePath(manifest.executableRelPath);
        const QByteArray originalBytes = readFileBytes(exePath);
        QVERIFY(!originalBytes.isEmpty());

        // 1. Tamper binary -> SHA-256 mismatch detected even without Ed25519
        QVERIFY(writeFileBytes(exePath, originalBytes + QByteArrayLiteral("\n# tampered\n")));
        const quesail::PluginVerificationResult tamperedShaRes = quesail::verifyPluginPackage(pkgDir, false);
        QVERIFY(!tamperedShaRes.valid);
        QVERIFY(!tamperedShaRes.sha256Matched);
        QVERIFY(!tamperedShaRes.error.isEmpty());

        // Restore original binary
        QVERIFY(writeFileBytes(exePath, originalBytes));
        QVERIFY(quesail::verifyPluginPackage(pkgDir, false).valid);

        // 2. Test Ed25519 signing + trust policy tamper detection if OpenSSL Ed25519 is active
        const quesail::Ed25519KeyPair publisher = quesail::generateEd25519KeyPair();
        if (!publisher.privateKeyHex.isEmpty()) {
            const QByteArray payload =
                (manifest.id + QLatin1Char(':') + manifest.version + QLatin1Char(':') + manifest.packageSha256).toUtf8();
            manifest.ed25519SignatureHex = quesail::signEd25519Hex(payload, publisher.privateKeyHex, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QVERIFY(writeFileBytes(manifestPath, QJsonDocument(quesail::pluginManifestToJson(manifest)).toJson(QJsonDocument::Indented)));

            quesail::PluginTrustPolicy policy;
            policy.requireCryptographicSignature = true;
            policy.trustedPublicKeysHex = {publisher.publicKeyHex};

            const quesail::PluginVerificationResult okTrust = quesail::verifyPluginPackageWithTrust(pkgDir, policy);
            QVERIFY2(okTrust.valid, qPrintable(okTrust.error));

            // Cross-verify Python template signing helper against C++ OpenSSL Ed25519 verifier
            const QString pythonExe = QStandardPaths::findExecutable(QStringLiteral("python3"));
            const QString genTool = QDir(sourceRoot_).filePath(
                QStringLiteral("plugins/examples/plugin-template/tools/generate_manifest.py"));
            if (!pythonExe.isEmpty() && QFileInfo::exists(genTool)) {
                QProcess pyTool;
                pyTool.start(pythonExe, {
                    genTool, QStringLiteral("sign"),
                    QStringLiteral("--plugin-dir"), pkgDir,
                    QStringLiteral("--private-key-hex"), publisher.privateKeyHex,
                });
                QVERIFY(pyTool.waitForFinished(5000));
                QCOMPARE(pyTool.exitCode(), 0);
                const quesail::PluginVerificationResult pySignedTrust =
                    quesail::verifyPluginPackageWithTrust(pkgDir, policy);
                QVERIFY2(pySignedTrust.valid, qPrintable(pySignedTrust.error));
            }

            // Tamper binary AND forge packageSha256 without valid Ed25519 private key -> rejected
            const QByteArray forgedBin = originalBytes + QByteArrayLiteral("\n# forged\n");
            QVERIFY(writeFileBytes(exePath, forgedBin));
            quesail::PluginManifest forgedManifest = manifest;
            forgedManifest.packageSha256 = sha256Hex(forgedBin);
            QVERIFY(writeFileBytes(manifestPath, QJsonDocument(quesail::pluginManifestToJson(forgedManifest)).toJson(QJsonDocument::Compact)));
            const quesail::PluginVerificationResult forgedRes = quesail::verifyPluginPackageWithTrust(pkgDir, policy);
            QVERIFY(!forgedRes.valid);

            // Restore binary & manifest, then flip 1 nibble in signature -> rejected
            QVERIFY(writeFileBytes(exePath, originalBytes));
            quesail::PluginManifest badSigManifest = manifest;
            badSigManifest.ed25519SignatureHex[0] =
                (badSigManifest.ed25519SignatureHex.at(0) == QLatin1Char('0')) ? QLatin1Char('1') : QLatin1Char('0');
            QVERIFY(writeFileBytes(manifestPath, QJsonDocument(quesail::pluginManifestToJson(badSigManifest)).toJson(QJsonDocument::Compact)));
            QVERIFY(!quesail::verifyPluginPackageWithTrust(pkgDir, policy).valid);

            // Restore valid manifest, verify revocation policy
            QVERIFY(writeFileBytes(manifestPath, QJsonDocument(quesail::pluginManifestToJson(manifest)).toJson(QJsonDocument::Compact)));
            quesail::PluginTrustPolicy revokedPolicy = policy;
            revokedPolicy.revokedPluginIds = {manifest.id};
            QVERIFY(!quesail::verifyPluginPackageWithTrust(pkgDir, revokedPolicy).valid);
        }

        // 3. Path traversal rejection
        quesail::PluginManifest traversalManifest = manifest;
        traversalManifest.executableRelPath = QStringLiteral("../outside");
        QVERIFY(writeFileBytes(manifestPath, QJsonDocument(quesail::pluginManifestToJson(traversalManifest)).toJson(QJsonDocument::Compact)));
        const quesail::PluginVerificationResult traversalRes = quesail::verifyPluginPackage(pkgDir, false);
        QVERIFY(!traversalRes.valid);
        QVERIFY(!traversalRes.executablePresent);
    }

    void outOfProcessRpcExecutionAndCrashTimeoutRecovery() {
#ifdef Q_OS_WIN
        QSKIP("POSIX shebang python example invocation test skipped on Windows");
#else
        if (QStandardPaths::findExecutable(QStringLiteral("python3")).isEmpty())
            QSKIP("python3 not available in PATH");

        const QString mdDir = QDir(sourceRoot_).filePath(QStringLiteral("plugins/examples/markdown-dictionary-export"));
        const QString maskDir = QDir(sourceRoot_).filePath(QStringLiteral("plugins/examples/custom-masking-tool"));

        QString err;
        const quesail::PluginManifest mdManifest =
            quesail::parsePluginManifest(readFileBytes(QDir(mdDir).filePath(QStringLiteral("manifest.json"))), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        const quesail::PluginManifest maskManifest =
            quesail::parsePluginManifest(readFileBytes(QDir(maskDir).filePath(QStringLiteral("manifest.json"))), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));

        // 1. Markdown dictionary export RPC
        quesail::PluginRpcRequest renderReq;
        renderReq.id = 101;
        renderReq.method = QStringLiteral("export.render");
        renderReq.params = QJsonObject{
            {QStringLiteral("database"), QStringLiteral("analytics")},
            {QStringLiteral("schema"), QStringLiteral("public")},
            {QStringLiteral("tables"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("orders")},
                    {QStringLiteral("comment"), QStringLiteral("订单表")},
                    {QStringLiteral("columns"), QJsonArray{
                        QJsonObject{{QStringLiteral("name"), QStringLiteral("id")},
                                    {QStringLiteral("type"), QStringLiteral("bigint")},
                                    {QStringLiteral("nullable"), false},
                                    {QStringLiteral("primaryKey"), true}},
                        QJsonObject{{QStringLiteral("name"), QStringLiteral("amount")},
                                    {QStringLiteral("type"), QStringLiteral("decimal(12,2)")},
                                    {QStringLiteral("nullable"), false}},
                    }},
                },
            }},
        };
        const quesail::PluginRpcResponse renderResp =
            quesail::PluginProcessHost::invokeRpc(mdManifest, mdDir, renderReq, 5000, 1024 * 1024);
        QVERIFY2(renderResp.ok, qPrintable(renderResp.errorMessage));
        QCOMPARE(renderResp.id, 101LL);
        const QJsonObject renderResult = renderResp.result.toObject();
        QCOMPARE(renderResult.value(QStringLiteral("tableCount")).toVariant().toInt(), 1);
        QCOMPARE(renderResult.value(QStringLiteral("columnCount")).toVariant().toInt(), 2);
        const QString mdContent = renderResult.value(QStringLiteral("content")).toString();
        QVERIFY(mdContent.contains(QStringLiteral("## orders")));
        QVERIFY(mdContent.contains(QStringLiteral("`amount`")));

        // 2. Custom masking tool RPC (rows + text)
        QJsonArray sampleRows;
        sampleRows.append(QJsonArray{1, QStringLiteral("13812345678"), QStringLiteral("alice@example.com"),
                                     QStringLiteral("tok_secret_value")});
        quesail::PluginRpcRequest maskRowsReq;
        maskRowsReq.id = 102;
        maskRowsReq.method = QStringLiteral("mask.rows");
        maskRowsReq.params = QJsonObject{
            {QStringLiteral("columns"), QJsonArray{QStringLiteral("id"), QStringLiteral("mobile"), QStringLiteral("email"), QStringLiteral("api_token")}},
            {QStringLiteral("rows"), sampleRows},
        };
        const quesail::PluginRpcResponse maskRowsResp =
            quesail::PluginProcessHost::invokeRpc(maskManifest, maskDir, maskRowsReq, 5000, 1024 * 1024);
        QVERIFY2(maskRowsResp.ok, qPrintable(maskRowsResp.errorMessage));
        const QJsonArray maskedRow =
            maskRowsResp.result.toObject().value(QStringLiteral("rows")).toArray().at(0).toArray();
        QCOMPARE(maskedRow.at(1).toString(), QStringLiteral("138****5678"));
        QCOMPARE(maskedRow.at(2).toString(), QStringLiteral("a***@example.com"));
        QCOMPARE(maskedRow.at(3).toString(), QStringLiteral("***REDACTED***"));

        // 3. Disabled plugin rejected before process spawn
        quesail::PluginManifest disabledManifest = mdManifest;
        disabledManifest.enabled = false;
        const quesail::PluginRpcResponse disabledResp =
            quesail::PluginProcessHost::invokeRpc(disabledManifest, mdDir, renderReq, 5000, 1024 * 1024);
        QVERIFY(!disabledResp.ok);
        QCOMPARE(disabledResp.errorCode, -32001);

        // 4. Clean process termination & recovery after hung/crashing plugin
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString faultyDir = temp.filePath(QStringLiteral("faulty-pkg"));
        const QString hangExe = QDir(faultyDir).filePath(QStringLiteral("bin/hang.sh"));
        QVERIFY(writeFileBytes(hangExe, QByteArrayLiteral("#!/bin/sh\nsleep 5\n")));
        QVERIFY(QFile::setPermissions(hangExe,
                                      QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        const QString crashExe = QDir(faultyDir).filePath(QStringLiteral("bin/crash.sh"));
        QVERIFY(writeFileBytes(crashExe, QByteArrayLiteral("#!/bin/sh\nexit 2\n")));
        QVERIFY(QFile::setPermissions(crashExe,
                                      QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        quesail::PluginManifest hangManifest;
        hangManifest.id = QStringLiteral("com.example.hang");
        hangManifest.name = QStringLiteral("Hang");
        hangManifest.version = QStringLiteral("1.0.0");
        hangManifest.apiVersion = quesail::pluginHostApiVersion;
        hangManifest.executableRelPath = QStringLiteral("bin/hang.sh");

        QElapsedTimer elapsed;
        elapsed.start();
        const quesail::PluginRpcResponse hangResp =
            quesail::PluginProcessHost::invokeRpc(hangManifest, faultyDir, renderReq, 150, 1024 * 1024);
        QVERIFY(!hangResp.ok);
        QCOMPARE(hangResp.errorCode, -32007);
        QVERIFY2(elapsed.elapsed() < 2500, "Timeout recovery took too long; child process was not terminated cleanly");

        quesail::PluginManifest crashManifest = hangManifest;
        crashManifest.executableRelPath = QStringLiteral("bin/crash.sh");
        const quesail::PluginRpcResponse crashResp =
            quesail::PluginProcessHost::invokeRpc(crashManifest, faultyDir, renderReq, 5000, 1024 * 1024);
        QVERIFY(!crashResp.ok);

        // Verify host recovers immediately and healthy plugins still work
        quesail::PluginRpcRequest handshakeReq;
        handshakeReq.id = 103;
        handshakeReq.method = QStringLiteral("plugin.handshake");
        const quesail::PluginRpcResponse recoveryResp =
            quesail::PluginProcessHost::invokeRpc(mdManifest, mdDir, handshakeReq, 5000, 1024 * 1024);
        QVERIFY2(recoveryResp.ok, qPrintable(recoveryResp.errorMessage));
        QCOMPARE(recoveryResp.result.toObject().value(QStringLiteral("id")).toString(), mdManifest.id);
#endif
    }
};

QTEST_GUILESS_MAIN(PluginExamplesTest)
#include "plugin_examples_test.moc"
